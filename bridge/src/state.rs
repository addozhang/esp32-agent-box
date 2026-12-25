use std::collections::HashMap;
use std::time::{Duration, Instant};
use chrono::{Local, Utc};

use crate::hook_agy::NormalizedEvent;
use crate::protocol::{AgentStatus, AlertKind, ServerMessage, SessionBrief};
use crate::title_render::render_title_mono1;

const MAX_SESSIONS: usize = 8;
const STALE_ACTIVE_SECS: u64 = 600;
const WAITING_SUBTASK_STALE_SECS: u64 = 300;
const SUBAGENT_DRAIN_GRACE_SECS: u64 = 15;
const SUBAGENT_STALE_SECS: u64 = 180;
const IDLE_EVICT_SECS: u64 = 180;
const DONE_YIELD_GRACE_SECS: u64 = 5;
const TITLE_REFRESH_SECS: u64 = 15;

#[derive(Debug, Clone)]
struct SubagentRecord {
    workspace: String,
    last_seen: Instant,
}

#[derive(Debug, Clone)]
pub struct SessionEntry {
    pub id: String,
    pub full_id: String,
    pub harness: String,
    pub workspace: String,
    pub title: String,
    pub title_resolved: bool,
    pub title_explicit: bool,
    pub title_checked_at: Option<Instant>,
    pub title_bmp: Option<(u16, u16, String)>,
    pub model: String,
    pub status: AgentStatus,
    pub waiting_subtask: bool,
    pub had_subagents: bool,
    pub subtask_drain_since: Option<Instant>,
    pub tool: String,
    pub arg: String,
    pub summary: String,
    pub tools_count: u32,
    pub turn_started_at: Instant,
    pub state_changed_at: Instant,
    pub last_updated_at: Instant,
}

impl SessionEntry {
    fn new(
        id: String,
        full_id: String,
        harness: String,
        workspace: String,
        model: String,
        now: Instant,
    ) -> Self {
        Self {
            id,
            full_id,
            harness,
            workspace,
            title: String::new(),
            title_resolved: false,
            title_explicit: false,
            title_checked_at: None,
            title_bmp: None,
            model,
            status: AgentStatus::Idle,
            waiting_subtask: false,
            had_subagents: false,
            subtask_drain_since: None,
            tool: String::new(),
            arg: String::new(),
            summary: "STANDBY".to_string(),
            tools_count: 0,
            turn_started_at: now,
            state_changed_at: now,
            last_updated_at: now,
        }
    }

    fn effective_title(&self) -> &str {
        if !self.title.is_empty() {
            &self.title
        } else {
            &self.workspace
        }
    }

    fn apply_title(&mut self, title: String, resolved: bool) {
        if title.is_empty() {
            return;
        }
        let changed = self.title != title;
        self.title = title;
        if resolved {
            self.title_resolved = true;
        }
        if changed || self.title_bmp.is_none() {
            self.title_bmp = render_title_mono1(&self.title);
        }
    }

    fn elapsed_ms(&self, now: Instant) -> u64 {
        match self.status {
            AgentStatus::Idle => 0,
            _ => now.saturating_duration_since(self.turn_started_at).as_millis() as u64,
        }
    }
}

pub fn now_ts_and_tz() -> (i64, i32) {
    let ts = Utc::now().timestamp();
    let tz_offset_s = Local::now().offset().local_minus_utc();
    (ts, tz_offset_s)
}

pub struct StateManager {
    sessions: Vec<SessionEntry>,
    active_subagents: HashMap<String, SubagentRecord>,
    active_idx: usize,
    done_hold: Duration,
}

impl StateManager {
    pub fn new(done_hold_secs: u64) -> Self {
        Self {
            sessions: Vec::new(),
            active_subagents: HashMap::new(),
            active_idx: 0,
            done_hold: Duration::from_secs(done_hold_secs),
        }
    }

    fn clear_subtask_flags(s: &mut SessionEntry, reset_had_subagents: bool) {
        s.waiting_subtask = false;
        s.subtask_drain_since = None;
        if reset_had_subagents {
            s.had_subagents = false;
        }
    }

    fn evict_session_by_full_id(&mut self, full_id: &str) -> bool {
        let Some(pos) = self
            .sessions
            .iter()
            .position(|s| s.full_id == full_id || s.id == full_id)
        else {
            return false;
        };
        self.sessions.remove(pos);
        if pos < self.active_idx {
            self.active_idx = self.active_idx.saturating_sub(1);
        } else if pos == self.active_idx {
            self.active_idx = self.best_non_idle_idx().unwrap_or(0);
        }
        if self.active_idx >= self.sessions.len() {
            self.active_idx = 0;
        }
        true
    }

    fn subagent_matches_parent(&self, sub_ws: &str, parent_idx: usize) -> bool {
        let Some(parent) = self.sessions.get(parent_idx) else {
            return false;
        };
        if parent.harness != "agy" {
            return false;
        }
        if !parent.workspace.is_empty() && sub_ws == parent.workspace {
            return true;
        }
        // Worktree fallback (swarm share/branch): only when no agy session has exact workspace match.
        let has_exact_match = self
            .sessions
            .iter()
            .any(|s| s.harness == "agy" && !s.workspace.is_empty() && s.workspace == sub_ws);
        if has_exact_match {
            return false;
        }
        if !parent.workspace.is_empty()
            && sub_ws.starts_with(&parent.workspace)
            && matches!(parent.status, AgentStatus::Thinking | AgentStatus::Tool)
        {
            return true;
        }
        if parent.waiting_subtask {
            let waiting_count = self
                .sessions
                .iter()
                .filter(|s| s.harness == "agy" && s.waiting_subtask)
                .count();
            if waiting_count == 1 {
                return true;
            }
        }
        false
    }

    fn active_subagents_for_parent(&self, parent_idx: usize) -> usize {
        self.active_subagents
            .values()
            .filter(|rec| self.subagent_matches_parent(&rec.workspace, parent_idx))
            .count()
    }

    fn sync_waiting_subtask_session(s: &mut SessionEntry, count: usize, now: Instant) -> bool {
        let prev_arg = s.arg.clone();
        if count > 0 {
            s.had_subagents = true;
            s.subtask_drain_since = None;
            s.last_updated_at = now;
            s.arg = format!("({} active)", count);
            s.summary = format!("SUBTASK {} ACTIVE", count);
        } else if s.had_subagents {
            s.subtask_drain_since.get_or_insert(now);
            s.arg = "finishing...".to_string();
            s.summary = "SUBTASK FINISHING".to_string();
        } else {
            s.arg = "running...".to_string();
            s.summary = "SUBTASK RUNNING".to_string();
        }
        s.arg != prev_arg
    }

    fn ensure_session(
        &mut self,
        id: &str,
        full_id: &str,
        harness: &str,
        workspace: &str,
        title_hint: &str,
        explicit_title: bool,
        model: &str,
        now: Instant,
    ) -> usize {
        let pos = if let Some(pos) = self.sessions.iter().position(|s| s.id == id) {
            let s = &mut self.sessions[pos];
            if !full_id.is_empty() {
                s.full_id = full_id.to_string();
            }
            if !harness.is_empty() {
                s.harness = harness.to_string();
            }
            if !workspace.is_empty() {
                s.workspace = workspace.to_string();
            }
            if !model.is_empty() && model != "auto" {
                s.model = model.to_string();
            }
            s.last_updated_at = now;
            pos
        } else {
            if self.sessions.len() >= MAX_SESSIONS {
                if let Some((oldest_idx, _)) = self
                    .sessions
                    .iter()
                    .enumerate()
                    .min_by_key(|(_, s)| s.last_updated_at)
                {
                    self.sessions.remove(oldest_idx);
                    if oldest_idx < self.active_idx {
                        self.active_idx = self.active_idx.saturating_sub(1);
                    } else if oldest_idx == self.active_idx {
                        self.active_idx = 0;
                    }
                }
            }
            self.sessions.push(SessionEntry::new(
                id.to_string(),
                full_id.to_string(),
                harness.to_string(),
                workspace.to_string(),
                model.to_string(),
                now,
            ));
            self.sessions.len() - 1
        };

        let s = &mut self.sessions[pos];
        if explicit_title && !title_hint.is_empty() {
            s.title_explicit = true;
            s.apply_title(title_hint.to_string(), true);
        } else if s.title.is_empty() && !title_hint.is_empty() {
            s.apply_title(title_hint.to_string(), false);
        }
        pos
    }

    /// Returns `Some(full_id)` if an Antigravity session needs its title fetched or refreshed via LS API.
    pub fn pending_title_lookup(&self, session_id: &str, now: Instant) -> Option<String> {
        let s = self.sessions.iter().find(|s| s.id == session_id)?;
        if s.harness != "agy" || s.title_explicit || s.full_id.is_empty() {
            return None;
        }
        if !s.title_resolved {
            return Some(s.full_id.clone());
        }
        let stale = s
            .title_checked_at
            .map_or(true, |t| now.saturating_duration_since(t) >= Duration::from_secs(TITLE_REFRESH_SECS));
        if stale {
            Some(s.full_id.clone())
        } else {
            None
        }
    }

    pub fn set_session_title(&mut self, full_id: &str, title: String) -> Vec<ServerMessage> {
        let now = Instant::now();
        let (ts, tz_offset_s) = now_ts_and_tz();
        let idx = match self
            .sessions
            .iter()
            .position(|s| s.full_id == full_id || s.id == full_id)
        {
            Some(i) => i,
            None => return Vec::new(),
        };

        self.sessions[idx].title_checked_at = Some(now);
        if title.is_empty()
            || (self.sessions[idx].title_resolved && self.sessions[idx].title == title)
        {
            return Vec::new();
        }

        self.sessions[idx].apply_title(title, true);

        let mut out = Vec::new();
        if idx == self.active_idx {
            if let Some(msg) = self.build_state_update(now, ts, tz_offset_s) {
                out.push(msg);
            }
            if let Some(bmp) = self.build_title_bitmap(ts) {
                out.push(bmp);
            }
        }
        out.push(self.build_sessions_sync(ts));
        out
    }

    fn best_non_idle_idx(&self) -> Option<usize> {
        self.sessions
            .iter()
            .enumerate()
            .filter_map(|(i, s)| {
                let prio: u8 = match s.status {
                    AgentStatus::Error => 3,
                    AgentStatus::Done => 2,
                    AgentStatus::Tool | AgentStatus::Thinking => 1,
                    AgentStatus::Idle => return None,
                };
                Some((i, prio, s.last_updated_at))
            })
            .max_by_key(|&(_, prio, updated)| (prio, updated))
            .map(|(i, _, _)| i)
    }

    fn should_take_focus(
        &self,
        incoming_idx: usize,
        high_priority: bool,
        incoming_active: bool,
        newly_started: bool,
        now: Instant,
    ) -> bool {
        if self.sessions.len() <= 1
            || self.active_idx >= self.sessions.len()
            || incoming_idx == self.active_idx
        {
            return true;
        }
        if high_priority {
            return true;
        }
        let cur = &self.sessions[self.active_idx];
        match cur.status {
            AgentStatus::Idle => true,
            AgentStatus::Done if incoming_active => {
                newly_started
                    || now.saturating_duration_since(cur.state_changed_at)
                        >= Duration::from_secs(DONE_YIELD_GRACE_SECS)
            }
            _ => false,
        }
    }

    pub fn apply_event(&mut self, ev: NormalizedEvent) -> (Vec<ServerMessage>, Option<String>) {
        self.apply_event_at(ev, Instant::now())
    }

    pub fn apply_event_at(
        &mut self,
        ev: NormalizedEvent,
        now: Instant,
    ) -> (Vec<ServerMessage>, Option<String>) {
        let (ts, tz_offset_s) = now_ts_and_tz();
        let mut out = Vec::new();
        let mut alert: Option<ServerMessage> = None;
        let prev_active_idx = self.active_idx;
        let touched_id: String;
        let touched_idx: usize;

        match ev {
            NormalizedEvent::SessionStart {
                harness,
                session_id,
                full_id,
                workspace,
                title_hint,
                explicit_title,
                model,
            } => {
                let idx = self.ensure_session(
                    &session_id,
                    &full_id,
                    &harness,
                    &workspace,
                    &title_hint,
                    explicit_title,
                    &model,
                    now,
                );
                let s = &mut self.sessions[idx];
                s.status = AgentStatus::Idle;
                Self::clear_subtask_flags(s, true);
                s.summary = "SESSION READY".to_string();
                s.state_changed_at = now;
                if self.should_take_focus(idx, false, false, false, now) {
                    self.active_idx = idx;
                }
                touched_id = session_id;
                touched_idx = idx;
            }
            NormalizedEvent::Thinking {
                harness,
                session_id,
                full_id,
                workspace,
                title_hint,
                explicit_title,
                model,
                invocation_num,
            } => {
                let idx = self.ensure_session(
                    &session_id,
                    &full_id,
                    &harness,
                    &workspace,
                    &title_hint,
                    explicit_title,
                    &model,
                    now,
                );
                let was_running = matches!(
                    self.sessions[idx].status,
                    AgentStatus::Thinking | AgentStatus::Tool
                );
                let newly_started = !was_running || invocation_num == 0;
                let s = &mut self.sessions[idx];
                let fresh_turn = invocation_num == 0
                    || matches!(s.status, AgentStatus::Idle | AgentStatus::Done | AgentStatus::Error);
                if fresh_turn {
                    s.turn_started_at = now;
                }
                Self::clear_subtask_flags(s, fresh_turn);
                s.status = AgentStatus::Thinking;
                s.tool = "thinking".to_string();
                s.arg = format!("turn #{}", invocation_num);
                s.summary = "THINKING".to_string();
                s.state_changed_at = now;
                if self.should_take_focus(idx, false, true, newly_started, now) {
                    self.active_idx = idx;
                }
                touched_id = session_id;
                touched_idx = idx;
            }
            NormalizedEvent::ToolStart {
                harness,
                session_id,
                full_id,
                workspace,
                title_hint,
                explicit_title,
                model,
                tool,
                arg,
            } => {
                let idx = self.ensure_session(
                    &session_id,
                    &full_id,
                    &harness,
                    &workspace,
                    &title_hint,
                    explicit_title,
                    &model,
                    now,
                );
                let was_running = matches!(
                    self.sessions[idx].status,
                    AgentStatus::Thinking | AgentStatus::Tool
                );
                let newly_started = !was_running;
                let s = &mut self.sessions[idx];
                let fresh_turn =
                    matches!(s.status, AgentStatus::Idle | AgentStatus::Done | AgentStatus::Error);
                if fresh_turn {
                    s.turn_started_at = now;
                }
                Self::clear_subtask_flags(s, fresh_turn);
                s.status = AgentStatus::Tool;
                s.tool = tool.clone();
                s.arg = arg.clone();
                s.tools_count = s.tools_count.saturating_add(1);
                s.summary = if arg.is_empty() {
                    tool
                } else {
                    format!("{} {}", tool, arg)
                };
                s.state_changed_at = now;
                if self.should_take_focus(idx, false, true, newly_started, now) {
                    self.active_idx = idx;
                }
                touched_id = session_id;
                touched_idx = idx;
            }
            NormalizedEvent::ToolError {
                harness,
                session_id,
                full_id,
                workspace,
                title_hint,
                explicit_title,
                model,
                tool,
                error,
            } => {
                let idx = self.ensure_session(
                    &session_id,
                    &full_id,
                    &harness,
                    &workspace,
                    &title_hint,
                    explicit_title,
                    &model,
                    now,
                );
                let s = &mut self.sessions[idx];
                s.tool = tool;
                s.arg = error.clone();
                s.summary = format!("ERR: {}", error);
                s.state_changed_at = now;
                if self.should_take_focus(idx, false, false, false, now) {
                    self.active_idx = idx;
                }
                touched_id = session_id;
                touched_idx = idx;
            }
            NormalizedEvent::Done {
                harness,
                session_id,
                full_id,
                workspace,
                title_hint,
                explicit_title,
                model,
                summary,
            } => {
                let idx = self.ensure_session(
                    &session_id,
                    &full_id,
                    &harness,
                    &workspace,
                    &title_hint,
                    explicit_title,
                    &model,
                    now,
                );
                let s = &mut self.sessions[idx];
                s.status = AgentStatus::Done;
                Self::clear_subtask_flags(s, true);
                s.summary = summary.clone();
                s.state_changed_at = now;
                self.active_idx = idx;
                touched_id = session_id.clone();
                touched_idx = idx;
                alert = Some(ServerMessage::EventAlert {
                    ts,
                    session_id,
                    kind: AlertKind::Done,
                    sound: "chime_done".to_string(),
                    summary,
                });
            }
            NormalizedEvent::Error {
                harness,
                session_id,
                full_id,
                workspace,
                title_hint,
                explicit_title,
                model,
                summary,
            } => {
                let idx = self.ensure_session(
                    &session_id,
                    &full_id,
                    &harness,
                    &workspace,
                    &title_hint,
                    explicit_title,
                    &model,
                    now,
                );
                let s = &mut self.sessions[idx];
                s.status = AgentStatus::Error;
                Self::clear_subtask_flags(s, true);
                s.summary = summary.clone();
                s.state_changed_at = now;
                self.active_idx = idx;
                touched_id = session_id.clone();
                touched_idx = idx;
                alert = Some(ServerMessage::EventAlert {
                    ts,
                    session_id,
                    kind: AlertKind::Error,
                    sound: "chime_error".to_string(),
                    summary,
                });
            }
            NormalizedEvent::Canceled {
                harness,
                session_id,
                full_id,
                workspace,
                title_hint,
                explicit_title,
                model,
            } => {
                let idx = self.ensure_session(
                    &session_id,
                    &full_id,
                    &harness,
                    &workspace,
                    &title_hint,
                    explicit_title,
                    &model,
                    now,
                );
                let s = &mut self.sessions[idx];
                s.status = AgentStatus::Idle;
                Self::clear_subtask_flags(s, true);
                s.tool.clear();
                s.arg.clear();
                s.summary = "CANCELED".to_string();
                s.state_changed_at = now;
                if idx == self.active_idx
                    || self
                        .sessions
                        .get(self.active_idx)
                        .map_or(true, |cur| cur.status == AgentStatus::Idle)
                {
                    if let Some(next_idx) = self.best_non_idle_idx() {
                        self.active_idx = next_idx;
                    }
                }
                touched_id = session_id;
                touched_idx = idx;
            }
            NormalizedEvent::WaitingSubtask {
                harness,
                session_id,
                full_id,
                workspace,
                title_hint,
                explicit_title,
                model,
            } => {
                let idx = self.ensure_session(
                    &session_id,
                    &full_id,
                    &harness,
                    &workspace,
                    &title_hint,
                    explicit_title,
                    &model,
                    now,
                );
                let sub_count = self.active_subagents_for_parent(idx);
                let was_running = matches!(
                    self.sessions[idx].status,
                    AgentStatus::Thinking | AgentStatus::Tool
                );
                let s = &mut self.sessions[idx];
                if !was_running {
                    s.turn_started_at = now;
                }
                s.status = AgentStatus::Tool;
                s.waiting_subtask = true;
                s.tool = "subtask".to_string();
                Self::sync_waiting_subtask_session(s, sub_count, now);
                s.state_changed_at = now;
                if self.should_take_focus(idx, false, true, !was_running, now) {
                    self.active_idx = idx;
                }
                touched_id = session_id;
                touched_idx = idx;
            }
            NormalizedEvent::SubagentActivity {
                harness: _,
                subagent_id,
                workspace,
            } => {
                let evicted = self.evict_session_by_full_id(&subagent_id);
                self.active_subagents.insert(
                    subagent_id,
                    SubagentRecord {
                        workspace: workspace.clone(),
                        last_seen: now,
                    },
                );
                let mut active_arg_changed = false;
                for i in 0..self.sessions.len() {
                    if !self.subagent_matches_parent(&workspace, i) {
                        continue;
                    }
                    let count = self.active_subagents_for_parent(i);
                    let s = &mut self.sessions[i];
                    if matches!(s.status, AgentStatus::Thinking | AgentStatus::Tool) {
                        s.had_subagents = true;
                        s.last_updated_at = now;
                    }
                    if s.waiting_subtask {
                        let changed = Self::sync_waiting_subtask_session(s, count, now);
                        if changed && i == self.active_idx {
                            active_arg_changed = true;
                        }
                    }
                }
                if evicted || active_arg_changed {
                    if let Some(msg) = self.build_state_update(now, ts, tz_offset_s) {
                        out.push(msg);
                    } else if evicted {
                        out.push(Self::build_standby_state_update(ts, tz_offset_s));
                    }
                    if evicted {
                        out.push(self.build_sessions_sync(ts));
                    }
                }
                return (out, None);
            }
            NormalizedEvent::SubagentStop {
                harness: _,
                subagent_id,
                workspace,
            } => {
                let evicted = self.evict_session_by_full_id(&subagent_id);
                let removed = self.active_subagents.remove(&subagent_id);
                let match_ws = removed
                    .as_ref()
                    .map(|r| r.workspace.as_str())
                    .unwrap_or(workspace.as_str());
                let mut active_arg_changed = false;
                for i in 0..self.sessions.len() {
                    if !self.subagent_matches_parent(match_ws, i) {
                        continue;
                    }
                    if self.sessions[i].waiting_subtask {
                        let count = self.active_subagents_for_parent(i);
                        let changed =
                            Self::sync_waiting_subtask_session(&mut self.sessions[i], count, now);
                        if changed && i == self.active_idx {
                            active_arg_changed = true;
                        }
                    }
                }
                if evicted || active_arg_changed {
                    if let Some(msg) = self.build_state_update(now, ts, tz_offset_s) {
                        out.push(msg);
                    } else if evicted {
                        out.push(Self::build_standby_state_update(ts, tz_offset_s));
                    }
                    if evicted {
                        out.push(self.build_sessions_sync(ts));
                    }
                }
                return (out, None);
            }
            NormalizedEvent::TitleUpdate {
                harness: _,
                session_id,
                full_id,
                title,
            } => {
                let mut updates = self.set_session_title(&full_id, title.clone());
                if updates.is_empty() && session_id != full_id {
                    updates = self.set_session_title(&session_id, title);
                }
                return (updates, None);
            }
            NormalizedEvent::Ignore => return (out, None),
        }

        let active_changed = (self.active_idx != prev_active_idx) || (touched_idx == self.active_idx);
        if active_changed {
            if let Some(msg) = self.build_state_update(now, ts, tz_offset_s) {
                out.push(msg);
            }
            if let Some(bmp) = self.build_title_bitmap(ts) {
                out.push(bmp);
            }
        }
        out.push(self.build_sessions_sync(ts));
        if let Some(alert_msg) = alert {
            out.push(alert_msg);
        }
        let lookup = self.pending_title_lookup(&touched_id, now);
        (out, lookup)
    }

    pub fn running_count(&self) -> usize {
        self.sessions
            .iter()
            .filter(|s| matches!(s.status, AgentStatus::Thinking | AgentStatus::Tool))
            .count()
    }

    pub fn status_report(&self) -> serde_json::Value {
        let now = Instant::now();
        let sessions: Vec<serde_json::Value> = self
            .sessions
            .iter()
            .enumerate()
            .map(|(i, s)| {
                serde_json::json!({
                    "active": i == self.active_idx,
                    "id": s.id,
                    "harness": s.harness,
                    "workspace": s.workspace,
                    "title": s.effective_title(),
                    "status": s.status,
                    "tool": s.tool,
                    "arg": s.arg,
                    "tools_count": s.tools_count,
                    "elapsed_ms": s.elapsed_ms(now),
                })
            })
            .collect();
        serde_json::json!({
            "active_idx": self.active_idx,
            "running_count": self.running_count(),
            "total_count": self.sessions.len(),
            "sessions": sessions,
        })
    }

    pub fn tick(&mut self) -> Vec<ServerMessage> {
        self.tick_at(Instant::now())
    }

    pub fn tick_at(&mut self, now: Instant) -> Vec<ServerMessage> {
        let mut changed = false;
        let mut alerts: Vec<ServerMessage> = Vec::new();
        let (ts, tz_offset_s) = now_ts_and_tz();
        let prev_active_id: Option<String> = self.sessions.get(self.active_idx).map(|s| s.id.clone());

        // Prune killed/lost subagents that never emitted Stop.
        let sub_stale = Duration::from_secs(SUBAGENT_STALE_SECS);
        let sub_before = self.active_subagents.len();
        self.active_subagents
            .retain(|_, rec| now.saturating_duration_since(rec.last_seen) < sub_stale);
        if self.active_subagents.len() != sub_before {
            for i in 0..self.sessions.len() {
                if self.sessions[i].waiting_subtask {
                    let count = self.active_subagents_for_parent(i);
                    if Self::sync_waiting_subtask_session(&mut self.sessions[i], count, now)
                        && i == self.active_idx
                    {
                        changed = true;
                    }
                }
            }
        }

        let stale_limit = Duration::from_secs(STALE_ACTIVE_SECS);
        let waiting_stale_limit = Duration::from_secs(WAITING_SUBTASK_STALE_SECS);
        let drain_grace = Duration::from_secs(SUBAGENT_DRAIN_GRACE_SECS);

        for i in 0..self.sessions.len() {
            if self.sessions[i].waiting_subtask {
                let count = self.active_subagents_for_parent(i);
                let drain_ready = count == 0
                    && self.sessions[i]
                        .subtask_drain_since
                        .map_or(false, |d| now.saturating_duration_since(d) >= drain_grace);
                if drain_ready {
                    let sid = {
                        let s = &mut self.sessions[i];
                        s.status = AgentStatus::Done;
                        Self::clear_subtask_flags(s, true);
                        s.summary = "SUBTASKS DONE".to_string();
                        s.state_changed_at = now;
                        s.id.clone()
                    };
                    self.active_idx = i;
                    alerts.push(ServerMessage::EventAlert {
                        ts,
                        session_id: sid,
                        kind: AlertKind::Done,
                        sound: "chime_done".to_string(),
                        summary: "SUBTASKS DONE".to_string(),
                    });
                    changed = true;
                    continue;
                }
                if count == 0
                    && now.saturating_duration_since(self.sessions[i].last_updated_at)
                        >= waiting_stale_limit
                {
                    let s = &mut self.sessions[i];
                    s.status = AgentStatus::Idle;
                    Self::clear_subtask_flags(s, true);
                    s.tool.clear();
                    s.arg.clear();
                    s.summary = "IDLE TIMEOUT".to_string();
                    s.state_changed_at = now;
                    changed = true;
                    continue;
                }
            }

            let s = &mut self.sessions[i];
            if matches!(s.status, AgentStatus::Done | AgentStatus::Error)
                && now.saturating_duration_since(s.state_changed_at) >= self.done_hold
            {
                s.status = AgentStatus::Idle;
                Self::clear_subtask_flags(s, true);
                s.tool.clear();
                s.arg.clear();
                s.summary = "STANDBY".to_string();
                s.state_changed_at = now;
                changed = true;
            } else if !s.waiting_subtask
                && matches!(s.status, AgentStatus::Thinking | AgentStatus::Tool)
                && now.saturating_duration_since(s.last_updated_at) >= stale_limit
            {
                s.status = AgentStatus::Idle;
                Self::clear_subtask_flags(s, true);
                s.tool.clear();
                s.arg.clear();
                s.summary = "IDLE TIMEOUT".to_string();
                s.state_changed_at = now;
                changed = true;
            }
        }

        let idle_evict = Duration::from_secs(IDLE_EVICT_SECS);
        let before_len = self.sessions.len();
        self.sessions.retain(|s| {
            !(s.status == AgentStatus::Idle
                && now.saturating_duration_since(s.state_changed_at) >= idle_evict)
        });
        if self.sessions.len() != before_len {
            changed = true;
            if let Some(ref aid) = prev_active_id {
                if let Some(new_pos) = self.sessions.iter().position(|s| &s.id == aid) {
                    self.active_idx = new_pos;
                } else {
                    self.active_idx = 0;
                }
            } else {
                self.active_idx = 0;
            }
        }

        if !self.sessions.is_empty()
            && self
                .sessions
                .get(self.active_idx)
                .map_or(false, |s| s.status == AgentStatus::Idle)
        {
            if let Some(next_idx) = self.best_non_idle_idx() {
                self.active_idx = next_idx;
                changed = true;
            }
        }

        if !changed {
            return Vec::new();
        }
        let mut out = Vec::new();
        if let Some(msg) = self.build_state_update(now, ts, tz_offset_s) {
            out.push(msg);
        } else {
            out.push(Self::build_standby_state_update(ts, tz_offset_s));
        }
        let cur_active_id = self.sessions.get(self.active_idx).map(|s| s.id.as_str());
        if cur_active_id != prev_active_id.as_deref() {
            if let Some(bmp) = self.build_title_bitmap(ts) {
                out.push(bmp);
            }
        }
        out.push(self.build_sessions_sync(ts));
        out.extend(alerts);
        out
    }

    pub fn handle_device_action(&mut self, action: &str) -> Vec<ServerMessage> {
        let now = Instant::now();
        let (ts, tz_offset_s) = now_ts_and_tz();
        match action {
            "next_session" => {
                if !self.sessions.is_empty() {
                    let len = self.sessions.len();
                    let has_non_idle = self.sessions.iter().any(|s| s.status != AgentStatus::Idle);
                    if has_non_idle {
                        for step in 1..=len {
                            let cand = (self.active_idx + step) % len;
                            if self.sessions[cand].status != AgentStatus::Idle {
                                self.active_idx = cand;
                                break;
                            }
                        }
                    } else {
                        self.active_idx = (self.active_idx + 1) % len;
                    }
                    let mut out = Vec::new();
                    if let Some(msg) = self.build_state_update(now, ts, tz_offset_s) {
                        out.push(msg);
                    }
                    if let Some(bmp) = self.build_title_bitmap(ts) {
                        out.push(bmp);
                    }
                    out.push(self.build_sessions_sync(ts));
                    return out;
                }
                Vec::new()
            }
            "ack" => {
                let prev_active_idx = self.active_idx;
                if let Some(s) = self.sessions.get_mut(self.active_idx) {
                    if matches!(s.status, AgentStatus::Done | AgentStatus::Error) {
                        s.status = AgentStatus::Idle;
                        Self::clear_subtask_flags(s, true);
                        s.tool.clear();
                        s.arg.clear();
                        s.summary = "STANDBY".to_string();
                        s.state_changed_at = now;
                        if let Some(next_idx) = self.best_non_idle_idx() {
                            self.active_idx = next_idx;
                        }
                        let mut out = Vec::new();
                        if let Some(msg) = self.build_state_update(now, ts, tz_offset_s) {
                            out.push(msg);
                        }
                        if self.active_idx != prev_active_idx {
                            if let Some(bmp) = self.build_title_bitmap(ts) {
                                out.push(bmp);
                            }
                        }
                        out.push(self.build_sessions_sync(ts));
                        return out;
                    }
                }
                Vec::new()
            }
            _ => Vec::new(),
        }
    }

    pub fn snapshot_messages(&self) -> Vec<ServerMessage> {
        let now = Instant::now();
        let (ts, tz_offset_s) = now_ts_and_tz();
        let mut out = vec![ServerMessage::Hello {
            ts,
            tz_offset_s,
            bridge_version: env!("CARGO_PKG_VERSION").to_string(),
        }];
        if let Some(msg) = self.build_state_update(now, ts, tz_offset_s) {
            out.push(msg);
            if let Some(bmp) = self.build_title_bitmap(ts) {
                out.push(bmp);
            }
        } else {
            out.push(Self::build_standby_state_update(ts, tz_offset_s));
        }
        out.push(self.build_sessions_sync(ts));
        out
    }

    fn build_standby_state_update(ts: i64, tz_offset_s: i32) -> ServerMessage {
        ServerMessage::StateUpdate {
            ts,
            tz_offset_s,
            session_id: String::new(),
            harness: String::new(),
            workspace: "standby".to_string(),
            title: "standby".to_string(),
            model: "auto".to_string(),
            status: AgentStatus::Idle,
            tool: String::new(),
            arg: String::new(),
            tools_count: 0,
            elapsed_ms: 0,
            summary: "WAITING HOOK".to_string(),
            sessions_count: 0,
            running_count: 0,
            active_idx: 0,
        }
    }

    fn build_state_update(
        &self,
        now: Instant,
        ts: i64,
        tz_offset_s: i32,
    ) -> Option<ServerMessage> {
        let s = self.sessions.get(self.active_idx)?;
        Some(ServerMessage::StateUpdate {
            ts,
            tz_offset_s,
            session_id: s.id.clone(),
            harness: s.harness.clone(),
            workspace: s.workspace.clone(),
            title: s.effective_title().to_string(),
            model: s.model.clone(),
            status: s.status,
            tool: s.tool.clone(),
            arg: s.arg.clone(),
            tools_count: s.tools_count,
            elapsed_ms: s.elapsed_ms(now),
            summary: s.summary.clone(),
            sessions_count: self.sessions.len(),
            running_count: self.running_count(),
            active_idx: self.active_idx,
        })
    }

    fn build_title_bitmap(&self, ts: i64) -> Option<ServerMessage> {
        let s = self.sessions.get(self.active_idx)?;
        let (w, h, b64) = s.title_bmp.as_ref()?;
        Some(ServerMessage::TitleBitmap {
            ts,
            session_id: s.id.clone(),
            w: *w,
            h: *h,
            b64: b64.clone(),
        })
    }

    fn build_sessions_sync(&self, ts: i64) -> ServerMessage {
        let sessions = self
            .sessions
            .iter()
            .map(|s| SessionBrief {
                id: s.id.clone(),
                harness: s.harness.clone(),
                workspace: s.workspace.clone(),
                title: s.effective_title().to_string(),
                status: s.status,
                tools_count: s.tools_count,
            })
            .collect();
        ServerMessage::SessionsSync {
            ts,
            active_idx: self.active_idx,
            running_count: self.running_count(),
            sessions,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_lifecycle_and_done_timeout() {
        let mut mgr = StateManager::new(30);
        let t0 = Instant::now();

        let (m1, lookup) = mgr.apply_event_at(
            NormalizedEvent::Thinking {
                harness: "agy".into(),
                session_id: "s1".into(),
                full_id: "s1-full".into(),
                workspace: "esp32-board".into(),
                title_hint: String::new(),
                explicit_title: false,
                model: "Gemini Neon".into(),
                invocation_num: 0,
            },
            t0,
        );
        assert!(matches!(&m1[0], ServerMessage::StateUpdate { status: AgentStatus::Thinking, .. }));
        assert_eq!(lookup.as_deref(), Some("s1-full"));

        let title_msgs = mgr.set_session_title("s1-full", "ESP32 Board Info".into());
        assert!(matches!(&title_msgs[0], ServerMessage::StateUpdate { title, .. } if title == "ESP32 Board Info"));

        // Setting the exact same resolved title produces no redundant broadcasts.
        let dup_msgs = mgr.set_session_title("s1-full", "ESP32 Board Info".into());
        assert!(dup_msgs.is_empty());

        let (m2, lookup2) = mgr.apply_event_at(
            NormalizedEvent::ToolStart {
                harness: "agy".into(),
                session_id: "s1".into(),
                full_id: "s1-full".into(),
                workspace: "esp32-board".into(),
                title_hint: String::new(),
                explicit_title: false,
                model: "Gemini Neon".into(),
                tool: "run_command".into(),
                arg: "cargo test".into(),
            },
            t0 + Duration::from_secs(2),
        );
        assert!(matches!(&m2[0], ServerMessage::StateUpdate { status: AgentStatus::Tool, tools_count: 1, title, .. } if title == "ESP32 Board Info"));
        assert!(lookup2.is_none());

        // After TITLE_REFRESH_SECS, lookup triggers again so sidebar renames propagate.
        let (_, lookup_refresh) = mgr.apply_event_at(
            NormalizedEvent::Thinking {
                harness: "agy".into(),
                session_id: "s1".into(),
                full_id: "s1-full".into(),
                workspace: "esp32-board".into(),
                title_hint: String::new(),
                explicit_title: false,
                model: "Gemini Neon".into(),
                invocation_num: 1,
            },
            t0 + Duration::from_secs(TITLE_REFRESH_SECS + 2),
        );
        assert_eq!(lookup_refresh.as_deref(), Some("s1-full"));
        let renamed_msgs = mgr.set_session_title("s1-full", "Renamed Session".into());
        assert!(matches!(&renamed_msgs[0], ServerMessage::StateUpdate { title, .. } if title == "Renamed Session"));

        let (m3, _) = mgr.apply_event_at(
            NormalizedEvent::Done {
                harness: "agy".into(),
                session_id: "s1".into(),
                full_id: "s1-full".into(),
                workspace: "esp32-board".into(),
                title_hint: String::new(),
                explicit_title: false,
                model: "Gemini Neon".into(),
                summary: "NO_TOOL_CALL".into(),
            },
            t0 + Duration::from_secs(5),
        );
        assert!(m3.iter().any(|m| matches!(m, ServerMessage::EventAlert { kind: AlertKind::Done, .. })));

        assert!(mgr.tick_at(t0 + Duration::from_secs(25)).is_empty());

        let m4 = mgr.tick_at(t0 + Duration::from_secs(36));
        assert!(matches!(&m4[0], ServerMessage::StateUpdate { status: AgentStatus::Idle, .. }));
    }

    #[test]
    fn test_multi_session_next() {
        let mut mgr = StateManager::new(30);
        let t0 = Instant::now();
        mgr.apply_event_at(
            NormalizedEvent::SessionStart {
                harness: "agy".into(),
                session_id: "s1".into(),
                full_id: "s1".into(),
                workspace: "alpha".into(),
                title_hint: "First Chat".into(),
                explicit_title: true,
                model: "auto".into(),
            },
            t0,
        );
        mgr.apply_event_at(
            NormalizedEvent::SessionStart {
                harness: "agy".into(),
                session_id: "s2".into(),
                full_id: "s2".into(),
                workspace: "beta".into(),
                title_hint: "Second Chat".into(),
                explicit_title: true,
                model: "auto".into(),
            },
            t0 + Duration::from_secs(1),
        );
        assert_eq!(mgr.active_idx, 1);
        let switched = mgr.handle_device_action("next_session");
        assert!(matches!(&switched[0], ServerMessage::StateUpdate { title, active_idx: 0, .. } if title == "First Chat"));
    }

    #[test]
    fn test_running_count_and_stale_timeout() {
        let mut mgr = StateManager::new(30);
        let t0 = Instant::now();
        mgr.apply_event_at(
            NormalizedEvent::Thinking {
                harness: "agy".into(),
                session_id: "s1".into(),
                full_id: "s1".into(),
                workspace: "a".into(),
                title_hint: "One".into(),
                explicit_title: true,
                model: "auto".into(),
                invocation_num: 0,
            },
            t0,
        );
        mgr.apply_event_at(
            NormalizedEvent::ToolStart {
                harness: "agy".into(),
                session_id: "s2".into(),
                full_id: "s2".into(),
                workspace: "b".into(),
                title_hint: "Two".into(),
                explicit_title: true,
                model: "auto".into(),
                tool: "read_file".into(),
                arg: "x".into(),
            },
            t0 + Duration::from_secs(1),
        );
        mgr.apply_event_at(
            NormalizedEvent::Done {
                harness: "agy".into(),
                session_id: "s3".into(),
                full_id: "s3".into(),
                workspace: "c".into(),
                title_hint: "Three".into(),
                explicit_title: true,
                model: "auto".into(),
                summary: "OK".into(),
            },
            t0 + Duration::from_secs(2),
        );
        assert_eq!(mgr.running_count(), 2);
        let report = mgr.status_report();
        assert_eq!(report["running_count"], 2);
        assert_eq!(report["total_count"], 3);

        // Stale timeout clears active sessions after 600s
        let expired = mgr.tick_at(t0 + Duration::from_secs(STALE_ACTIVE_SECS + 5));
        assert!(!expired.is_empty());
        assert_eq!(mgr.running_count(), 0);
    }

    #[test]
    fn test_multi_active_focus_and_auto_handoff() {
        let mut mgr = StateManager::new(30);
        let t0 = Instant::now();

        // s1 starts Thinking -> takes focus from empty/idle
        mgr.apply_event_at(
            NormalizedEvent::Thinking {
                harness: "agy".into(),
                session_id: "s1".into(),
                full_id: "s1".into(),
                workspace: "alpha".into(),
                title_hint: "Session One".into(),
                explicit_title: true,
                model: "auto".into(),
                invocation_num: 0,
            },
            t0,
        );
        assert_eq!(mgr.active_idx, 0);

        // s2 starts Tool while s1 is active -> must NOT steal focus, only SessionsSync
        let (bg_msgs, _) = mgr.apply_event_at(
            NormalizedEvent::ToolStart {
                harness: "agy".into(),
                session_id: "s2".into(),
                full_id: "s2".into(),
                workspace: "beta".into(),
                title_hint: "Session Two".into(),
                explicit_title: true,
                model: "auto".into(),
                tool: "run_command".into(),
                arg: "cargo test".into(),
            },
            t0 + Duration::from_secs(1),
        );
        assert_eq!(mgr.active_idx, 0);
        assert_eq!(bg_msgs.len(), 1);
        assert!(matches!(
            &bg_msgs[0],
            ServerMessage::SessionsSync { running_count: 2, active_idx: 0, .. }
        ));

        // Manual K1 switches to s2; background s1 ToolStart must NOT steal focus back
        let switched = mgr.handle_device_action("next_session");
        assert_eq!(mgr.active_idx, 1);
        assert!(matches!(
            &switched[0],
            ServerMessage::StateUpdate { session_id, .. } if session_id == "s2"
        ));
        let (bg_msgs2, _) = mgr.apply_event_at(
            NormalizedEvent::ToolStart {
                harness: "agy".into(),
                session_id: "s1".into(),
                full_id: "s1".into(),
                workspace: "alpha".into(),
                title_hint: "Session One".into(),
                explicit_title: true,
                model: "auto".into(),
                tool: "read_file".into(),
                arg: "main.rs".into(),
            },
            t0 + Duration::from_secs(2),
        );
        assert_eq!(mgr.active_idx, 1);
        assert_eq!(bg_msgs2.len(), 1);

        // s1 Done preempts focus and emits alert
        let (done_msgs, _) = mgr.apply_event_at(
            NormalizedEvent::Done {
                harness: "agy".into(),
                session_id: "s1".into(),
                full_id: "s1".into(),
                workspace: "alpha".into(),
                title_hint: "Session One".into(),
                explicit_title: true,
                model: "auto".into(),
                summary: "OK".into(),
            },
            t0 + Duration::from_secs(3),
        );
        assert_eq!(mgr.active_idx, 0);
        assert!(done_msgs.iter().any(|m| matches!(m, ServerMessage::EventAlert { kind: AlertKind::Done, .. })));

        // Ack s1 -> automatically hands focus back to still-running s2
        let ack_msgs = mgr.handle_device_action("ack");
        assert_eq!(mgr.active_idx, 1);
        assert!(matches!(
            &ack_msgs[0],
            ServerMessage::StateUpdate { session_id, status: AgentStatus::Tool, .. } if session_id == "s2"
        ));

        // s1 Done again, then 30s hold expires via tick_at -> auto-handoff back to s2
        mgr.apply_event_at(
            NormalizedEvent::Done {
                harness: "agy".into(),
                session_id: "s1".into(),
                full_id: "s1".into(),
                workspace: "alpha".into(),
                title_hint: "Session One".into(),
                explicit_title: true,
                model: "auto".into(),
                summary: "OK2".into(),
            },
            t0 + Duration::from_secs(4),
        );
        assert_eq!(mgr.active_idx, 0);
        // Keep s2 fresh so it doesn't hit stale timeout while we test s1's 30s expiry
        let tick_msgs = mgr.tick_at(t0 + Duration::from_secs(35));
        assert_eq!(mgr.active_idx, 1);
        assert!(matches!(
            &tick_msgs[0],
            ServerMessage::StateUpdate { session_id, status: AgentStatus::Tool, .. } if session_id == "s2"
        ));

        // s2 also expires -> Idle; then s1 Thinking auto-takes focus from Idle
        let expire_all = mgr.tick_at(t0 + Duration::from_secs(STALE_ACTIVE_SECS + 10));
        assert_eq!(mgr.running_count(), 0);
        assert!(matches!(
            &expire_all[0],
            ServerMessage::StateUpdate { status: AgentStatus::Idle, .. }
        ));
        let (wake_msgs, _) = mgr.apply_event_at(
            NormalizedEvent::Thinking {
                harness: "agy".into(),
                session_id: "s1".into(),
                full_id: "s1".into(),
                workspace: "alpha".into(),
                title_hint: "Session One".into(),
                explicit_title: true,
                model: "auto".into(),
                invocation_num: 1,
            },
            t0 + Duration::from_secs(STALE_ACTIVE_SECS + 15),
        );
        // s1 was evicted after 180s idle, so waking it re-adds s1 at index 1 and auto-takes focus
        assert_eq!(mgr.active_idx, 1);
        assert_eq!(mgr.sessions[mgr.active_idx].id, "s1");
        assert!(matches!(
            &wake_msgs[0],
            ServerMessage::StateUpdate { session_id, status: AgentStatus::Thinking, .. } if session_id == "s1"
        ));
    }

    #[test]
    fn test_idle_eviction_and_k1_skips_idle() {
        let mut mgr = StateManager::new(30);
        let t0 = Instant::now();

        mgr.apply_event_at(
            NormalizedEvent::Thinking {
                harness: "agy".into(),
                session_id: "s1".into(),
                full_id: "s1".into(),
                workspace: "alpha".into(),
                title_hint: "Active 1".into(),
                explicit_title: true,
                model: "auto".into(),
                invocation_num: 0,
            },
            t0,
        );
        mgr.apply_event_at(
            NormalizedEvent::SessionStart {
                harness: "agy".into(),
                session_id: "s2".into(),
                full_id: "s2".into(),
                workspace: "beta".into(),
                title_hint: "Idle 2".into(),
                explicit_title: true,
                model: "auto".into(),
            },
            t0 + Duration::from_secs(1),
        );
        mgr.apply_event_at(
            NormalizedEvent::ToolStart {
                harness: "agy".into(),
                session_id: "s3".into(),
                full_id: "s3".into(),
                workspace: "gamma".into(),
                title_hint: "Active 3".into(),
                explicit_title: true,
                model: "auto".into(),
                tool: "read_file".into(),
                arg: "a.rs".into(),
            },
            t0 + Duration::from_secs(2),
        );

        // K1 skips idle s2: s1 (0) -> s3 (2) -> s1 (0) -> s3 (2)
        assert_eq!(mgr.active_idx, 0);
        mgr.handle_device_action("next_session");
        assert_eq!(mgr.active_idx, 2);
        mgr.handle_device_action("next_session");
        assert_eq!(mgr.active_idx, 0);
        mgr.handle_device_action("next_session");
        assert_eq!(mgr.active_idx, 2);

        // Before 180s idle timeout, s2 is still present
        assert!(mgr.tick_at(t0 + Duration::from_secs(179)).is_empty());
        assert_eq!(mgr.sessions.len(), 3);

        // After 180s idle timeout, s2 is evicted and active_idx shifts 2 -> 1 (still s3)
        let evict_msgs = mgr.tick_at(t0 + Duration::from_secs(185));
        assert_eq!(mgr.sessions.len(), 2);
        assert_eq!(mgr.active_idx, 1);
        assert_eq!(mgr.sessions[mgr.active_idx].id, "s3");
        assert!(matches!(
            &evict_msgs[0],
            ServerMessage::StateUpdate { session_id, sessions_count: 2, active_idx: 1, .. }
                if session_id == "s3"
        ));

        // Expire s1/s3 to Idle, then advance past 180s -> both evicted & standby emitted
        mgr.tick_at(t0 + Duration::from_secs(STALE_ACTIVE_SECS + 10));
        assert_eq!(mgr.running_count(), 0);
        assert_eq!(mgr.sessions.len(), 2);

        let cleared = mgr.tick_at(t0 + Duration::from_secs(STALE_ACTIVE_SECS + 10 + 185));
        assert_eq!(mgr.sessions.len(), 0);
        assert!(matches!(
            &cleared[0],
            ServerMessage::StateUpdate { sessions_count: 0, status: AgentStatus::Idle, .. }
        ));
        assert!(matches!(
            &cleared[1],
            ServerMessage::SessionsSync { sessions, .. } if sessions.is_empty()
        ));
    }

    #[test]
    fn test_done_yields_to_newly_started_session() {
        let mut mgr = StateManager::new(30);
        let t0 = Instant::now();

        // s1 finishes (Done)
        mgr.apply_event_at(
            NormalizedEvent::Done {
                harness: "agy".into(),
                session_id: "s1".into(),
                full_id: "s1".into(),
                workspace: "alpha".into(),
                title_hint: "Done 1".into(),
                explicit_title: true,
                model: "auto".into(),
                summary: "OK".into(),
            },
            t0,
        );
        assert_eq!(mgr.active_idx, 0);

        // s2 starts a brand new turn 1s later -> immediately switches to s2
        let (start_msgs, _) = mgr.apply_event_at(
            NormalizedEvent::Thinking {
                harness: "agy".into(),
                session_id: "s2".into(),
                full_id: "s2".into(),
                workspace: "beta".into(),
                title_hint: "Active 2".into(),
                explicit_title: true,
                model: "auto".into(),
                invocation_num: 0,
            },
            t0 + Duration::from_secs(1),
        );
        assert_eq!(mgr.active_idx, 1);
        assert!(matches!(
            &start_msgs[0],
            ServerMessage::StateUpdate { session_id, status: AgentStatus::Thinking, .. } if session_id == "s2"
        ));

        // s2 moves to Tool, then s1 finishes Done -> preempts focus to s1
        mgr.apply_event_at(
            NormalizedEvent::ToolStart {
                harness: "agy".into(),
                session_id: "s2".into(),
                full_id: "s2".into(),
                workspace: "beta".into(),
                title_hint: "Active 2".into(),
                explicit_title: true,
                model: "auto".into(),
                tool: "read_file".into(),
                arg: "a.rs".into(),
            },
            t0 + Duration::from_secs(2),
        );
        mgr.apply_event_at(
            NormalizedEvent::Done {
                harness: "agy".into(),
                session_id: "s1".into(),
                full_id: "s1".into(),
                workspace: "alpha".into(),
                title_hint: "Done 1".into(),
                explicit_title: true,
                model: "auto".into(),
                summary: "OK2".into(),
            },
            t0 + Duration::from_secs(3),
        );
        assert_eq!(mgr.active_idx, 0);

        // 1s later (< 5s grace), already-running s2 fires ToolStart -> stay on s1 Done banner
        let (grace_msgs, _) = mgr.apply_event_at(
            NormalizedEvent::ToolStart {
                harness: "agy".into(),
                session_id: "s2".into(),
                full_id: "s2".into(),
                workspace: "beta".into(),
                title_hint: "Active 2".into(),
                explicit_title: true,
                model: "auto".into(),
                tool: "edit_file".into(),
                arg: "b.rs".into(),
            },
            t0 + Duration::from_secs(4),
        );
        assert_eq!(mgr.active_idx, 0);
        assert_eq!(grace_msgs.len(), 1);

        // 6s later (>= 5s grace), already-running s2 fires ToolStart -> yields back to s2
        let (yield_msgs, _) = mgr.apply_event_at(
            NormalizedEvent::ToolStart {
                harness: "agy".into(),
                session_id: "s2".into(),
                full_id: "s2".into(),
                workspace: "beta".into(),
                title_hint: "Active 2".into(),
                explicit_title: true,
                model: "auto".into(),
                tool: "run_command".into(),
                arg: "cargo test".into(),
            },
            t0 + Duration::from_secs(9),
        );
        assert_eq!(mgr.active_idx, 1);
        assert!(matches!(
            &yield_msgs[0],
            ServerMessage::StateUpdate { session_id, status: AgentStatus::Tool, .. } if session_id == "s2"
        ));
    }

    #[test]
    fn test_waiting_subtask_stays_active_without_done_alert() {
        let mut mgr = StateManager::new(30);
        let t0 = Instant::now();

        mgr.apply_event_at(
            NormalizedEvent::Thinking {
                harness: "agy".into(),
                session_id: "s1".into(),
                full_id: "s1".into(),
                workspace: "hugo_blog".into(),
                title_hint: "Review Hugo Blog".into(),
                explicit_title: true,
                model: "auto".into(),
                invocation_num: 0,
            },
            t0,
        );
        let (wait_msgs, _) = mgr.apply_event_at(
            NormalizedEvent::WaitingSubtask {
                harness: "agy".into(),
                session_id: "s1".into(),
                full_id: "s1".into(),
                workspace: "hugo_blog".into(),
                title_hint: "Review Hugo Blog".into(),
                explicit_title: true,
                model: "auto".into(),
            },
            t0 + Duration::from_secs(2),
        );
        assert_eq!(mgr.running_count(), 1);
        assert!(!wait_msgs.iter().any(|m| matches!(m, ServerMessage::EventAlert { .. })));
        assert!(matches!(
            &wait_msgs[0],
            ServerMessage::StateUpdate { status: AgentStatus::Tool, tool, .. } if tool == "subtask"
        ));

        // Past 30s done_hold: must remain active, not expire to Idle
        assert!(mgr.tick_at(t0 + Duration::from_secs(40)).is_empty());
        assert_eq!(mgr.running_count(), 1);

        // Once fullyIdle:true arrives as Done, transitions to Done and emits alert
        let (done_msgs, _) = mgr.apply_event_at(
            NormalizedEvent::Done {
                harness: "agy".into(),
                session_id: "s1".into(),
                full_id: "s1".into(),
                workspace: "hugo_blog".into(),
                title_hint: "Review Hugo Blog".into(),
                explicit_title: true,
                model: "auto".into(),
                summary: "NO_TOOL_CALL".into(),
            },
            t0 + Duration::from_secs(50),
        );
        assert!(done_msgs.iter().any(|m| matches!(m, ServerMessage::EventAlert { kind: AlertKind::Done, .. })));
    }

    #[test]
    fn test_generic_dsh_session_and_live_title_update() {
        let mut mgr = StateManager::new(30);
        let t0 = Instant::now();

        // Antigravity session s1 namespaced as "agy:s1"
        mgr.apply_event_at(
            NormalizedEvent::Thinking {
                harness: "agy".into(),
                session_id: "agy:s1".into(),
                full_id: "agy:s1".into(),
                workspace: "esp32-agent-box".into(),
                title_hint: "Board Setup".into(),
                explicit_title: true,
                model: "auto".into(),
                invocation_num: 0,
            },
            t0,
        );

        // DeepSeek Harness session with same raw id "s1" namespaced as "dsh:s1"
        let (dsh_msgs, lookup) = mgr.apply_event_at(
            NormalizedEvent::Thinking {
                harness: "dsh".into(),
                session_id: "dsh:s1".into(),
                full_id: "dsh:s1".into(),
                workspace: "demo-api".into(),
                title_hint: String::new(),
                explicit_title: false,
                model: "deepseek-chat".into(),
                invocation_num: 0,
            },
            t0 + Duration::from_secs(1),
        );
        assert!(lookup.is_none(), "dsh sessions must never trigger Antigravity lookup");
        assert_eq!(mgr.running_count(), 2);
        assert_eq!(dsh_msgs.len(), 1); // background event emits SessionsSync only

        let (title_msgs, lookup2) = mgr.apply_event_at(
            NormalizedEvent::TitleUpdate {
                harness: "dsh".into(),
                session_id: "dsh:s1".into(),
                full_id: "dsh:s1".into(),
                title: "重构认证模块".into(),
            },
            t0 + Duration::from_secs(2),
        );
        assert!(lookup2.is_none());
        assert!(!title_msgs.is_empty());
        let dsh_entry = mgr.sessions.iter().find(|s| s.id == "dsh:s1").unwrap();
        assert_eq!(dsh_entry.harness, "dsh");
        assert_eq!(dsh_entry.title, "重构认证模块");
        assert_eq!(dsh_entry.status, AgentStatus::Thinking);
        assert!(dsh_entry.title_bmp.is_some());
        let report = mgr.status_report();
        assert_eq!(report["sessions"][0]["harness"], "agy");
        assert_eq!(report["sessions"][1]["harness"], "dsh");
    }

    #[test]
    fn test_swarm_subagents_folded_and_auto_done_on_drain() {
        let mut mgr = StateManager::new(30);
        let t0 = Instant::now();

        // Main coordinator starts Thinking
        mgr.apply_event_at(
            NormalizedEvent::Thinking {
                harness: "agy".into(),
                session_id: "agy:coord".into(),
                full_id: "agy:coord".into(),
                workspace: "cmdtab".into(),
                title_hint: "Swarm Review".into(),
                explicit_title: true,
                model: "auto".into(),
                invocation_num: 0,
            },
            t0,
        );

        // Two workers start BEFORE coordinator receives Stop(fullyIdle: false)
        let (w1, _) = mgr.apply_event_at(
            NormalizedEvent::SubagentActivity {
                harness: "agy".into(),
                subagent_id: "agy:w1".into(),
                workspace: "cmdtab".into(),
            },
            t0 + Duration::from_secs(1),
        );
        let (w2, _) = mgr.apply_event_at(
            NormalizedEvent::SubagentActivity {
                harness: "agy".into(),
                subagent_id: "agy:w2".into(),
                workspace: "cmdtab".into(),
            },
            t0 + Duration::from_secs(1),
        );
        assert!(w1.is_empty());
        assert!(w2.is_empty());
        assert_eq!(mgr.sessions.len(), 1);

        // Parent enters WaitingSubtask -> immediately reflects (2 active)
        let (wait_msgs, _) = mgr.apply_event_at(
            NormalizedEvent::WaitingSubtask {
                harness: "agy".into(),
                session_id: "agy:coord".into(),
                full_id: "agy:coord".into(),
                workspace: "cmdtab".into(),
                title_hint: "Swarm Review".into(),
                explicit_title: true,
                model: "auto".into(),
            },
            t0 + Duration::from_secs(2),
        );
        assert!(matches!(
            &wait_msgs[0],
            ServerMessage::StateUpdate { status: AgentStatus::Tool, tool, arg, .. }
                if tool == "subtask" && arg == "(2 active)"
        ));

        // Repeated worker activity with same count produces zero redundant StateUpdates
        let (dup, _) = mgr.apply_event_at(
            NormalizedEvent::SubagentActivity {
                harness: "agy".into(),
                subagent_id: "agy:w1".into(),
                workspace: "cmdtab".into(),
            },
            t0 + Duration::from_secs(5),
        );
        assert!(dup.is_empty());

        // Worker 1 stops -> drops to (1 active), NO EventAlert
        let (s1, _) = mgr.apply_event_at(
            NormalizedEvent::SubagentStop {
                harness: "agy".into(),
                subagent_id: "agy:w1".into(),
                workspace: "cmdtab".into(),
            },
            t0 + Duration::from_secs(10),
        );
        assert!(!s1.iter().any(|m| matches!(m, ServerMessage::EventAlert { .. })));
        assert!(matches!(
            &s1[0],
            ServerMessage::StateUpdate { arg, .. } if arg == "(1 active)"
        ));

        // Worker 2 stops -> finishing..., NO EventAlert yet
        let (s2, _) = mgr.apply_event_at(
            NormalizedEvent::SubagentStop {
                harness: "agy".into(),
                subagent_id: "agy:w2".into(),
                workspace: "cmdtab".into(),
            },
            t0 + Duration::from_secs(20),
        );
        assert!(!s2.iter().any(|m| matches!(m, ServerMessage::EventAlert { .. })));
        assert!(matches!(
            &s2[0],
            ServerMessage::StateUpdate { arg, .. } if arg == "finishing..."
        ));

        // Before 15s grace expires, monitor worker wakes briefly -> cancels drain timer
        let (mon_on, _) = mgr.apply_event_at(
            NormalizedEvent::SubagentActivity {
                harness: "agy".into(),
                subagent_id: "agy:monitor".into(),
                workspace: "cmdtab".into(),
            },
            t0 + Duration::from_secs(30),
        );
        assert!(matches!(
            &mon_on[0],
            ServerMessage::StateUpdate { arg, .. } if arg == "(1 active)"
        ));
        assert!(mgr.tick_at(t0 + Duration::from_secs(40)).is_empty());

        // Monitor stops -> re-arms 15s drain timer
        mgr.apply_event_at(
            NormalizedEvent::SubagentStop {
                harness: "agy".into(),
                subagent_id: "agy:monitor".into(),
                workspace: "cmdtab".into(),
            },
            t0 + Duration::from_secs(42),
        );
        assert!(mgr.tick_at(t0 + Duration::from_secs(56)).is_empty());

        // After 15s grace -> auto-settles to Done with 1 EventAlert::Done
        let done_msgs = mgr.tick_at(t0 + Duration::from_secs(58));
        assert_eq!(mgr.sessions.len(), 1);
        assert!(matches!(
            &done_msgs[0],
            ServerMessage::StateUpdate { status: AgentStatus::Done, summary, .. }
                if summary == "SUBTASKS DONE"
        ));
        assert!(done_msgs.iter().any(|m| matches!(
            m,
            ServerMessage::EventAlert { kind: AlertKind::Done, summary, .. }
                if summary == "SUBTASKS DONE"
        )));
    }

    #[test]
    fn test_subagent_worktree_fallback_matching() {
        let mut mgr = StateManager::new(30);
        let t0 = Instant::now();

        mgr.apply_event_at(
            NormalizedEvent::WaitingSubtask {
                harness: "agy".into(),
                session_id: "agy:coord".into(),
                full_id: "agy:coord".into(),
                workspace: "cmdtab".into(),
                title_hint: "Swarm".into(),
                explicit_title: true,
                model: "auto".into(),
            },
            t0,
        );

        let (msgs, _) = mgr.apply_event_at(
            NormalizedEvent::SubagentActivity {
                harness: "agy".into(),
                subagent_id: "agy:wt1".into(),
                workspace: "cmdtab-wt-1".into(),
            },
            t0 + Duration::from_secs(1),
        );
        assert_eq!(mgr.sessions.len(), 1);
        assert!(matches!(
            &msgs[0],
            ServerMessage::StateUpdate { arg, .. } if arg == "(1 active)"
        ));
    }

    #[test]
    fn test_stale_killed_subagent_pruned_and_auto_done() {
        let mut mgr = StateManager::new(30);
        let t0 = Instant::now();

        mgr.apply_event_at(
            NormalizedEvent::WaitingSubtask {
                harness: "agy".into(),
                session_id: "agy:coord".into(),
                full_id: "agy:coord".into(),
                workspace: "cmdtab".into(),
                title_hint: "Swarm".into(),
                explicit_title: true,
                model: "auto".into(),
            },
            t0,
        );
        mgr.apply_event_at(
            NormalizedEvent::SubagentActivity {
                harness: "agy".into(),
                subagent_id: "agy:killed".into(),
                workspace: "cmdtab".into(),
            },
            t0 + Duration::from_secs(1),
        );

        // Still tracked before 180s stale limit
        assert!(mgr.tick_at(t0 + Duration::from_secs(170)).is_empty());
        assert_eq!(mgr.active_subagents.len(), 1);

        // Pruned after 180s -> switches to finishing...
        let pruned_msgs = mgr.tick_at(t0 + Duration::from_secs(182));
        assert_eq!(mgr.active_subagents.len(), 0);
        assert!(matches!(
            &pruned_msgs[0],
            ServerMessage::StateUpdate { arg, .. } if arg == "finishing..."
        ));

        // 15s later -> auto-settles to Done
        let done_msgs = mgr.tick_at(t0 + Duration::from_secs(198));
        assert!(done_msgs.iter().any(|m| matches!(
            m,
            ServerMessage::EventAlert { kind: AlertKind::Done, .. }
        )));
    }

    #[test]
    fn test_waiting_subtask_without_subagents_stays_active_then_silent_idle() {
        let mut mgr = StateManager::new(30);
        let t0 = Instant::now();

        mgr.apply_event_at(
            NormalizedEvent::WaitingSubtask {
                harness: "agy".into(),
                session_id: "agy:bg".into(),
                full_id: "agy:bg".into(),
                workspace: "build-repo".into(),
                title_hint: "Long Compile".into(),
                explicit_title: true,
                model: "auto".into(),
            },
            t0,
        );

        // Still running after 120s (e.g., background shell compile)
        assert!(mgr.tick_at(t0 + Duration::from_secs(120)).is_empty());
        assert_eq!(mgr.running_count(), 1);

        // After 300s without activity -> silently returns to Idle (NO Done alert)
        let idle_msgs = mgr.tick_at(t0 + Duration::from_secs(WAITING_SUBTASK_STALE_SECS + 1));
        assert_eq!(mgr.running_count(), 0);
        assert!(matches!(
            &idle_msgs[0],
            ServerMessage::StateUpdate { status: AgentStatus::Idle, .. }
        ));
        assert!(!idle_msgs.iter().any(|m| matches!(m, ServerMessage::EventAlert { .. })));
    }

    #[test]
    fn test_canceled_parent_not_resurrected_by_subagent_stop() {
        let mut mgr = StateManager::new(30);
        let t0 = Instant::now();

        mgr.apply_event_at(
            NormalizedEvent::WaitingSubtask {
                harness: "agy".into(),
                session_id: "agy:coord".into(),
                full_id: "agy:coord".into(),
                workspace: "cmdtab".into(),
                title_hint: "Swarm".into(),
                explicit_title: true,
                model: "auto".into(),
            },
            t0,
        );
        mgr.apply_event_at(
            NormalizedEvent::SubagentActivity {
                harness: "agy".into(),
                subagent_id: "agy:w1".into(),
                workspace: "cmdtab".into(),
            },
            t0 + Duration::from_secs(1),
        );
        mgr.apply_event_at(
            NormalizedEvent::Canceled {
                harness: "agy".into(),
                session_id: "agy:coord".into(),
                full_id: "agy:coord".into(),
                workspace: "cmdtab".into(),
                title_hint: "Swarm".into(),
                explicit_title: true,
                model: "auto".into(),
            },
            t0 + Duration::from_secs(2),
        );

        let (late_stop, _) = mgr.apply_event_at(
            NormalizedEvent::SubagentStop {
                harness: "agy".into(),
                subagent_id: "agy:w1".into(),
                workspace: "cmdtab".into(),
            },
            t0 + Duration::from_secs(5),
        );
        assert!(late_stop.is_empty());
        assert!(mgr.tick_at(t0 + Duration::from_secs(25)).is_empty());
        assert_eq!(mgr.sessions[0].status, AgentStatus::Idle);
    }

    #[test]
    fn test_subagent_activity_evicts_premature_session() {
        let mut mgr = StateManager::new(30);
        let t0 = Instant::now();

        mgr.apply_event_at(
            NormalizedEvent::Thinking {
                harness: "agy".into(),
                session_id: "agy:coord".into(),
                full_id: "agy:coord".into(),
                workspace: "esp32-board".into(),
                title_hint: "Coordinator".into(),
                explicit_title: true,
                model: "auto".into(),
                invocation_num: 0,
            },
            t0,
        );
        // Simulate a worker that was prematurely registered as a top-level session
        mgr.apply_event_at(
            NormalizedEvent::Thinking {
                harness: "agy".into(),
                session_id: "agy:zombie".into(),
                full_id: "agy:zombie-full".into(),
                workspace: "esp32-board".into(),
                title_hint: "Zombie".into(),
                explicit_title: true,
                model: "auto".into(),
                invocation_num: 0,
            },
            t0 + Duration::from_secs(1),
        );
        assert_eq!(mgr.sessions.len(), 2);

        // Once classified as subagent, SubagentActivity evicts the premature session cleanly
        let (msgs, _) = mgr.apply_event_at(
            NormalizedEvent::SubagentActivity {
                harness: "agy".into(),
                subagent_id: "agy:zombie-full".into(),
                workspace: "esp32-board".into(),
            },
            t0 + Duration::from_secs(2),
        );
        assert_eq!(mgr.sessions.len(), 1);
        assert_eq!(mgr.sessions[0].id, "agy:coord");
        assert_eq!(mgr.active_idx, 0);
        assert!(msgs.iter().any(|m| matches!(m, ServerMessage::SessionsSync { .. })));
    }
}
