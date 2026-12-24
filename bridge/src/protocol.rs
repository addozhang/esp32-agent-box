use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum AgentStatus {
    Idle,
    Thinking,
    Tool,
    Done,
    Error,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum AlertKind {
    Done,
    Error,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct SessionBrief {
    pub id: String,
    #[serde(default)]
    pub harness: String,
    pub workspace: String,
    #[serde(default)]
    pub title: String,
    pub status: AgentStatus,
    pub tools_count: u32,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(tag = "type", rename_all = "snake_case")]
pub enum ServerMessage {
    Hello {
        ts: i64,
        tz_offset_s: i32,
        bridge_version: String,
    },
    StateUpdate {
        ts: i64,
        tz_offset_s: i32,
        session_id: String,
        #[serde(default)]
        harness: String,
        workspace: String,
        #[serde(default)]
        title: String,
        model: String,
        status: AgentStatus,
        tool: String,
        arg: String,
        tools_count: u32,
        elapsed_ms: u64,
        summary: String,
        sessions_count: usize,
        #[serde(default)]
        running_count: usize,
        active_idx: usize,
    },
    TitleBitmap {
        ts: i64,
        session_id: String,
        w: u16,
        h: u16,
        b64: String,
    },
    EventAlert {
        ts: i64,
        session_id: String,
        kind: AlertKind,
        sound: String,
        summary: String,
    },
    SessionsSync {
        ts: i64,
        active_idx: usize,
        #[serde(default)]
        running_count: usize,
        sessions: Vec<SessionBrief>,
    },
    Heartbeat {
        ts: i64,
        tz_offset_s: i32,
    },
}

impl ServerMessage {
    pub fn to_ndjson(&self) -> Result<String, serde_json::Error> {
        let mut s = serde_json::to_string(self)?;
        s.push('\n');
        Ok(s)
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(tag = "type", rename_all = "snake_case")]
pub enum DeviceMessage {
    DeviceAction { action: String },
    Ping,
}
