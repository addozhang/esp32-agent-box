use std::collections::HashMap;
use std::fs::File;
use std::io::{BufRead, BufReader};
use std::path::Path;
use std::sync::{Mutex, OnceLock};
use serde::{Deserialize, Serialize};
use serde_json::Value;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct HookEnvelope {
    #[serde(default, rename = "conversationId")]
    pub conversation_id: String,
    #[serde(default, rename = "hookEventName")]
    pub hook_event_name: String,
    #[serde(default, rename = "workspacePaths")]
    pub workspace_paths: Vec<String>,
    #[serde(default)]
    pub cwd: String,
    #[serde(default, rename = "modelName")]
    pub model_name: String,
    #[serde(default, rename = "lastUserInput")]
    pub last_user_input: String,
    #[serde(default, rename = "transcriptPath")]
    pub transcript_path: String,
    #[serde(default, rename = "title")]
    pub title: String,
    #[serde(default, rename = "toolCall")]
    pub tool_call: Option<ToolCallPayload>,
    #[serde(default)]
    pub error: String,
    #[serde(default, rename = "terminationReason")]
    pub termination_reason: String,
    #[serde(default, rename = "fullyIdle")]
    pub fully_idle: Option<bool>,
    #[serde(default, rename = "invocationNum")]
    pub invocation_num: Option<u32>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ToolCallPayload {
    #[serde(default)]
    pub id: String,
    #[serde(default)]
    pub name: String,
    #[serde(default)]
    pub args: Value,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum NormalizedEvent {
    SessionStart {
        harness: String,
        session_id: String,
        full_id: String,
        workspace: String,
        title_hint: String,
        explicit_title: bool,
        model: String,
    },
    Thinking {
        harness: String,
        session_id: String,
        full_id: String,
        workspace: String,
        title_hint: String,
        explicit_title: bool,
        model: String,
        invocation_num: u32,
    },
    ToolStart {
        harness: String,
        session_id: String,
        full_id: String,
        workspace: String,
        title_hint: String,
        explicit_title: bool,
        model: String,
        tool: String,
        arg: String,
    },
    ToolError {
        harness: String,
        session_id: String,
        full_id: String,
        workspace: String,
        title_hint: String,
        explicit_title: bool,
        model: String,
        tool: String,
        error: String,
    },
    Done {
        harness: String,
        session_id: String,
        full_id: String,
        workspace: String,
        title_hint: String,
        explicit_title: bool,
        model: String,
        summary: String,
    },
    Error {
        harness: String,
        session_id: String,
        full_id: String,
        workspace: String,
        title_hint: String,
        explicit_title: bool,
        model: String,
        summary: String,
    },
    Canceled {
        harness: String,
        session_id: String,
        full_id: String,
        workspace: String,
        title_hint: String,
        explicit_title: bool,
        model: String,
    },
    WaitingSubtask {
        harness: String,
        session_id: String,
        full_id: String,
        workspace: String,
        title_hint: String,
        explicit_title: bool,
        model: String,
    },
    TitleUpdate {
        harness: String,
        session_id: String,
        full_id: String,
        title: String,
    },
    SubagentActivity {
        harness: String,
        subagent_id: String,
        workspace: String,
    },
    SubagentStop {
        harness: String,
        subagent_id: String,
        workspace: String,
    },
    Ignore,
}

pub struct ParsedSocketMessage {
    pub event: NormalizedEvent,
    pub ls_addr: Option<String>,
    pub csrf: Option<String>,
}

pub fn parse_socket_line(raw: &str) -> Result<ParsedSocketMessage, serde_json::Error> {
    let v: Value = serde_json::from_str(raw)?;
    if v.get("harness").and_then(|x| x.as_str()).is_some() {
        return Ok(ParsedSocketMessage {
            event: crate::hook_generic::parse_generic_value(&v),
            ls_addr: None,
            csrf: None,
        });
    }
    if let Some(payload) = v.get("payload") {
        let env: HookEnvelope = serde_json::from_value(payload.clone())?;
        let ls_addr = v
            .get("ls_addr")
            .and_then(|x| x.as_str())
            .filter(|s| !s.is_empty())
            .map(|s| s.to_string());
        let csrf = v
            .get("csrf")
            .and_then(|x| x.as_str())
            .filter(|s| !s.is_empty())
            .map(|s| s.to_string());
        return Ok(ParsedSocketMessage {
            event: normalize(&env),
            ls_addr,
            csrf,
        });
    }
    let env: HookEnvelope = serde_json::from_value(v)?;
    Ok(ParsedSocketMessage {
        event: normalize(&env),
        ls_addr: None,
        csrf: None,
    })
}

#[allow(dead_code)]
pub fn parse_hook_json(raw: &str) -> Result<NormalizedEvent, serde_json::Error> {
    let env: HookEnvelope = serde_json::from_str(raw)?;
    Ok(normalize(&env))
}

pub(crate) fn namespaced_ids(harness: &str, raw_id: &str) -> (String, String) {
    let id_part = if raw_id.trim().is_empty() {
        "default"
    } else {
        raw_id.trim()
    };
    let full_id = format!("{}:{}", harness, id_part);
    let session_id = if full_id.len() <= 16 {
        full_id.clone()
    } else {
        let prefix = format!("{}:", harness);
        let avail = 16usize.saturating_sub(prefix.len());
        let suffix: String = id_part.chars().take(avail).collect();
        format!("{}{}", prefix, suffix)
    };
    (session_id, full_id)
}

pub(crate) fn basename(path: &str) -> String {
    let p = path.trim().trim_end_matches('/');
    if p.is_empty() {
        return String::new();
    }
    Path::new(p)
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or(p)
        .to_string()
}

fn extract_workspace(env: &HookEnvelope) -> String {
    let from_cwd = basename(&env.cwd);
    if !from_cwd.is_empty() {
        return from_cwd;
    }
    if let Some(first) = env.workspace_paths.first() {
        let from_ws = basename(first);
        if !from_ws.is_empty() {
            return from_ws;
        }
    }
    "workspace".to_string()
}

pub(crate) fn truncate_ascii(s: &str, max_chars: usize) -> String {
    let cleaned: String = s
        .chars()
        .map(|c| if c == '\n' || c == '\r' || c == '\t' { ' ' } else { c })
        .collect();
    let trimmed = cleaned.trim();
    let mut out = String::new();
    for (i, ch) in trimmed.chars().enumerate() {
        if i >= max_chars {
            out.push_str("...");
            break;
        }
        out.push(ch);
    }
    out
}

fn extract_title_hint(env: &HookEnvelope) -> (String, bool) {
    let explicit = truncate_ascii(&env.title, 64);
    if !explicit.is_empty() {
        return (explicit, true);
    }
    (String::new(), false)
}

fn extract_tool_arg(tool_name: &str, args: &Value) -> String {
    let obj = match args.as_object() {
        Some(m) => m,
        None => return String::new(),
    };

    if let Some(cmd) = obj.get("CommandLine").and_then(|v| v.as_str()) {
        return truncate_ascii(cmd, 42);
    }
    if let Some(path) = obj
        .get("Path")
        .or_else(|| obj.get("AbsolutePath"))
        .or_else(|| obj.get("TargetFile"))
        .and_then(|v| v.as_str())
    {
        return truncate_ascii(&basename(path), 42);
    }
    if let Some(q) = obj.get("query").and_then(|v| v.as_str()) {
        return truncate_ascii(q, 42);
    }
    if let Some(summary) = obj.get("toolSummary").and_then(|v| v.as_str()) {
        return truncate_ascii(summary, 42);
    }
    if let Some(focus) = obj.get("focus").and_then(|v| v.as_str()) {
        return truncate_ascii(focus, 42);
    }
    if tool_name == "run_command" {
        if let Some(c) = obj.get("command").and_then(|v| v.as_str()) {
            return truncate_ascii(c, 42);
        }
    }
    for key in ["name", "Role", "TypeName", "Action"] {
        if let Some(v) = obj.get(key).and_then(|x| x.as_str()) {
            return truncate_ascii(v, 42);
        }
    }
    String::new()
}

/// Reads only the first line of an Antigravity `transcript.jsonl` to distinguish user chats
/// (`"type":"USER_INPUT"`) from subagent/swarm workers (`"type":"SYSTEM_MESSAGE"`).
/// Returns `None` when the path is empty, missing, unreadable, or lacks a `type` field.
pub(crate) fn detect_subagent_from_transcript(path: &str) -> Option<bool> {
    let trimmed = path.trim();
    if trimmed.is_empty() {
        return None;
    }
    let file = File::open(trimmed).ok()?;
    let mut reader = BufReader::new(file);
    let mut first_line = String::new();
    let bytes = reader.read_line(&mut first_line).ok()?;
    if bytes == 0 {
        return None;
    }
    let v: Value = serde_json::from_str(first_line.trim()).ok()?;
    match v.get("type").and_then(|x| x.as_str()) {
        Some("SYSTEM_MESSAGE") => Some(true),
        Some("USER_INPUT") => Some(false),
        _ => None,
    }
}

fn classify_subagent_cached(conv_id: &str, transcript_path: &str) -> Option<bool> {
    static CACHE: OnceLock<Mutex<HashMap<String, bool>>> = OnceLock::new();
    let cache = CACHE.get_or_init(|| Mutex::new(HashMap::new()));
    if !conv_id.is_empty() {
        if let Ok(guard) = cache.lock() {
            if let Some(&val) = guard.get(conv_id) {
                return Some(val);
            }
        }
    }
    let detected = detect_subagent_from_transcript(transcript_path)?;
    if !conv_id.is_empty() {
        if let Ok(mut guard) = cache.lock() {
            if guard.len() > 512 {
                guard.clear();
            }
            guard.insert(conv_id.to_string(), detected);
        }
    }
    Some(detected)
}

pub fn normalize(env: &HookEnvelope) -> NormalizedEvent {
    let harness = "agy".to_string();
    let (session_id, full_id) = namespaced_ids(&harness, &env.conversation_id);
    let workspace = extract_workspace(env);

    // Check transcript step 0 (cached once decided) to fold subagent / swarm workers under parent.
    // While step 0 is not flushed yet, any event with empty lastUserInput and non-empty transcriptPath
    // is provisionally routed as subagent activity (without caching) so it never spawns a zombie session.
    let subagent_class = classify_subagent_cached(&env.conversation_id, &env.transcript_path);
    let provisional_subagent = subagent_class.is_none()
        && env.last_user_input.trim().is_empty()
        && !env.transcript_path.trim().is_empty();
    if subagent_class == Some(true) || provisional_subagent {
        return match env.hook_event_name.as_str() {
            "PreInvocation" | "PreToolUse" => NormalizedEvent::SubagentActivity {
                harness,
                subagent_id: full_id,
                workspace,
            },
            "Stop" => NormalizedEvent::SubagentStop {
                harness,
                subagent_id: full_id,
                workspace,
            },
            _ => NormalizedEvent::Ignore,
        };
    }

    let (title_hint, explicit_title) = extract_title_hint(env);
    let model = if env.model_name.trim().is_empty() {
        "auto".to_string()
    } else {
        truncate_ascii(&env.model_name, 24)
    };

    match env.hook_event_name.as_str() {
        "SessionStart" => NormalizedEvent::SessionStart {
            harness,
            session_id,
            full_id,
            workspace,
            title_hint,
            explicit_title,
            model,
        },
        "PreInvocation" => NormalizedEvent::Thinking {
            harness,
            session_id,
            full_id,
            workspace,
            title_hint,
            explicit_title,
            model,
            invocation_num: env.invocation_num.unwrap_or(0),
        },
        "PreToolUse" => {
            let (tool, arg) = match &env.tool_call {
                Some(tc) => (
                    truncate_ascii(&tc.name, 24),
                    extract_tool_arg(&tc.name, &tc.args),
                ),
                None => ("tool".to_string(), String::new()),
            };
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
            }
        }
        "PostToolUse" => {
            if !env.error.trim().is_empty() {
                let tool = env
                    .tool_call
                    .as_ref()
                    .map(|tc| truncate_ascii(&tc.name, 24))
                    .unwrap_or_else(|| "tool".to_string());
                NormalizedEvent::ToolError {
                    harness,
                    session_id,
                    full_id,
                    workspace,
                    title_hint,
                    explicit_title,
                    model,
                    tool,
                    error: truncate_ascii(&env.error, 48),
                }
            } else {
                NormalizedEvent::Ignore
            }
        }
        "PostInvocation" => NormalizedEvent::Ignore,
        "Stop" => {
            let reason = env.termination_reason.trim();
            if reason == "ERROR" || !env.error.trim().is_empty() {
                let msg = if !env.error.trim().is_empty() {
                    truncate_ascii(&env.error, 48)
                } else {
                    "STOP ERROR".to_string()
                };
                NormalizedEvent::Error {
                    harness,
                    session_id,
                    full_id,
                    workspace,
                    title_hint,
                    explicit_title,
                    model,
                    summary: msg,
                }
            } else if reason == "USER_CANCELED" || reason.contains("CANCEL") {
                NormalizedEvent::Canceled {
                    harness,
                    session_id,
                    full_id,
                    workspace,
                    title_hint,
                    explicit_title,
                    model,
                }
            } else if env.fully_idle == Some(false) {
                NormalizedEvent::WaitingSubtask {
                    harness,
                    session_id,
                    full_id,
                    workspace,
                    title_hint,
                    explicit_title,
                    model,
                }
            } else {
                let summary = if reason.is_empty() {
                    "NO_TOOL_CALL".to_string()
                } else {
                    truncate_ascii(reason, 36)
                };
                NormalizedEvent::Done {
                    harness,
                    session_id,
                    full_id,
                    workspace,
                    title_hint,
                    explicit_title,
                    model,
                    summary,
                }
            }
        }
        _ => NormalizedEvent::Ignore,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_pre_tool_use_run_command() {
        let raw = r#"{
            "conversationId": "00000000-0000-0000-0000-000000000001",
            "hookEventName": "PreToolUse",
            "cwd": "/workspace/esp32-agent-box",
            "modelName": "Gemini Neon",
            "toolCall": {
                "id": "toolu_1",
                "name": "run_command",
                "args": { "CommandLine": "cargo test --lib" }
            }
        }"#;
        let ev = parse_hook_json(raw).unwrap();
        match ev {
            NormalizedEvent::ToolStart {
                harness,
                full_id,
                session_id,
                workspace,
                tool,
                arg,
                model,
                ..
            } => {
                assert_eq!(harness, "agy");
                assert_eq!(full_id, "agy:00000000-0000-0000-0000-000000000001");
                assert_eq!(session_id, "agy:00000000-000");
                assert_eq!(workspace, "esp32-agent-box");
                assert_eq!(tool, "run_command");
                assert_eq!(arg, "cargo test --lib");
                assert_eq!(model, "Gemini Neon");
            }
            other => panic!("unexpected event: {:?}", other),
        }
    }

    #[test]
    fn test_pre_tool_use_read_file() {
        let raw = r#"{
            "conversationId": "sess-2",
            "hookEventName": "PreToolUse",
            "workspacePaths": ["/tmp/my-app"],
            "toolCall": {
                "name": "read_file",
                "args": { "Path": "/workspace/esp32-agent-box/README.md" }
            }
        }"#;
        let ev = parse_hook_json(raw).unwrap();
        match ev {
            NormalizedEvent::ToolStart {
                workspace, tool, arg, ..
            } => {
                assert_eq!(workspace, "my-app");
                assert_eq!(tool, "read_file");
                assert_eq!(arg, "README.md");
            }
            other => panic!("unexpected event: {:?}", other),
        }
    }

    #[test]
    fn test_stop_done_and_error() {
        let ok = parse_hook_json(
            r#"{"conversationId":"s1","hookEventName":"Stop","cwd":"/a/b","terminationReason":"NO_TOOL_CALL"}"#,
        )
        .unwrap();
        assert!(matches!(ok, NormalizedEvent::Done { summary, .. } if summary == "NO_TOOL_CALL"));

        let err = parse_hook_json(
            r#"{"conversationId":"s1","hookEventName":"Stop","cwd":"/a/b","terminationReason":"ERROR","error":"exit status 1"}"#,
        )
        .unwrap();
        assert!(matches!(err, NormalizedEvent::Error { summary, .. } if summary == "exit status 1"));

        let cancel = parse_hook_json(
            r#"{"conversationId":"s1","hookEventName":"Stop","cwd":"/a/b","terminationReason":"USER_CANCELED"}"#,
        )
        .unwrap();
        assert!(matches!(cancel, NormalizedEvent::Canceled { .. }));
    }

    #[test]
    fn test_stop_not_fully_idle_waits_for_subtask() {
        let waiting = parse_hook_json(
            r#"{"conversationId":"s1","hookEventName":"Stop","cwd":"/a/b","terminationReason":"NO_TOOL_CALL","fullyIdle":false}"#,
        )
        .unwrap();
        assert!(matches!(waiting, NormalizedEvent::WaitingSubtask { .. }));

        let done = parse_hook_json(
            r#"{"conversationId":"s1","hookEventName":"Stop","cwd":"/a/b","terminationReason":"NO_TOOL_CALL","fullyIdle":true}"#,
        )
        .unwrap();
        assert!(matches!(done, NormalizedEvent::Done { summary, .. } if summary == "NO_TOOL_CALL"));
    }

    #[test]
    fn test_socket_wrapper_with_creds() {
        let wrapped = r#"{
            "payload": {"conversationId":"abc","hookEventName":"PreInvocation","cwd":"/x/y","title":"My Chat"},
            "ls_addr": "127.0.0.1:5000",
            "csrf": "secret-tok"
        }"#;
        let msg = parse_socket_line(wrapped).unwrap();
        assert_eq!(msg.ls_addr.as_deref(), Some("127.0.0.1:5000"));
        assert_eq!(msg.csrf.as_deref(), Some("secret-tok"));
        assert!(matches!(
            msg.event,
            NormalizedEvent::Thinking { title_hint, explicit_title: true, .. } if title_hint == "My Chat"
        ));
    }

    #[test]
    fn test_missing_title_defers_to_workspace_or_db_lookup() {
        let tmp = std::env::temp_dir().join("agy_test_transcript.jsonl");
        let line1 = serde_json::json!({
            "step_index": 0,
            "type": "USER_INPUT",
            "content": "<USER_REQUEST>\nInspect @[README.md] and summarize the architecture\n</USER_REQUEST>"
        });
        std::fs::write(&tmp, format!("{}\n", line1)).unwrap();

        let raw = serde_json::json!({
            "conversationId": "conv-tr-1",
            "hookEventName": "PreInvocation",
            "cwd": "/workspace/esp32-agent-box",
            "lastUserInput": "yes",
            "transcriptPath": tmp.to_str().unwrap()
        })
        .to_string();

        let ev = parse_hook_json(&raw).unwrap();
        let _ = std::fs::remove_file(&tmp);
        match ev {
            NormalizedEvent::Thinking {
                title_hint,
                explicit_title,
                ..
            } => {
                assert!(!explicit_title);
                assert_eq!(title_hint, "");
            }
            other => panic!("unexpected event: {:?}", other),
        }
    }

    #[test]
    fn test_subagent_detection_from_transcript() {
        let dir = std::env::temp_dir();
        let worker_tr = dir.join("agy_test_worker_transcript.jsonl");
        let main_tr = dir.join("agy_test_main_transcript.jsonl");
        let missing_tr = dir.join("agy_test_does_not_exist_transcript.jsonl");

        std::fs::write(
            &worker_tr,
            "{\"step_index\":0,\"source\":\"SYSTEM\",\"type\":\"SYSTEM_MESSAGE\",\"content\":\"brief\"}\n",
        )
        .unwrap();
        std::fs::write(
            &main_tr,
            "{\"step_index\":0,\"source\":\"USER_EXPLICIT\",\"type\":\"USER_INPUT\",\"content\":\"hi\"}\n",
        )
        .unwrap();
        let _ = std::fs::remove_file(&missing_tr);

        assert_eq!(detect_subagent_from_transcript(worker_tr.to_str().unwrap()), Some(true));
        assert_eq!(detect_subagent_from_transcript(main_tr.to_str().unwrap()), Some(false));
        assert_eq!(detect_subagent_from_transcript(missing_tr.to_str().unwrap()), None);
        assert_eq!(detect_subagent_from_transcript(""), None);

        // Worker PreToolUse -> SubagentActivity; worker Stop -> SubagentStop; SessionStart -> Ignore
        let w_tool = serde_json::json!({
            "conversationId": "worker-detect-1",
            "hookEventName": "PreToolUse",
            "cwd": "/workspace/cmdtab",
            "transcriptPath": worker_tr.to_str().unwrap(),
            "toolCall": { "name": "read_file", "args": { "Path": "/workspace/cmdtab/a.swift" } }
        })
        .to_string();
        assert!(matches!(
            parse_hook_json(&w_tool).unwrap(),
            NormalizedEvent::SubagentActivity { workspace, subagent_id, .. }
                if workspace == "cmdtab" && subagent_id == "agy:worker-detect-1"
        ));

        let w_stop = serde_json::json!({
            "conversationId": "worker-detect-1",
            "hookEventName": "Stop",
            "cwd": "/workspace/cmdtab",
            "transcriptPath": worker_tr.to_str().unwrap(),
            "terminationReason": "NO_TOOL_CALL"
        })
        .to_string();
        assert!(matches!(
            parse_hook_json(&w_stop).unwrap(),
            NormalizedEvent::SubagentStop { workspace, subagent_id, .. }
                if workspace == "cmdtab" && subagent_id == "agy:worker-detect-1"
        ));

        let w_start = serde_json::json!({
            "conversationId": "worker-detect-1",
            "hookEventName": "SessionStart",
            "cwd": "/workspace/cmdtab",
            "transcriptPath": worker_tr.to_str().unwrap()
        })
        .to_string();
        assert!(matches!(parse_hook_json(&w_start).unwrap(), NormalizedEvent::Ignore));

        // Unready SessionStart with empty lastUserInput & missing transcript -> Ignore
        let unready = serde_json::json!({
            "conversationId": "unready-detect-1",
            "hookEventName": "SessionStart",
            "cwd": "/workspace/cmdtab",
            "transcriptPath": missing_tr.to_str().unwrap()
        })
        .to_string();
        assert!(matches!(parse_hook_json(&unready).unwrap(), NormalizedEvent::Ignore));

        // Main USER_INPUT conversation -> normal Thinking
        let main_ev = serde_json::json!({
            "conversationId": "main-detect-1",
            "hookEventName": "PreInvocation",
            "cwd": "/workspace/cmdtab",
            "transcriptPath": main_tr.to_str().unwrap()
        })
        .to_string();
        assert!(matches!(
            parse_hook_json(&main_ev).unwrap(),
            NormalizedEvent::Thinking { workspace, .. } if workspace == "cmdtab"
        ));

        let _ = std::fs::remove_file(&worker_tr);
        let _ = std::fs::remove_file(&main_tr);
    }

    #[test]
    fn test_provisional_subagent_before_transcript_flush() {
        let late_tr = std::env::temp_dir().join("agy_test_late_main_transcript.jsonl");
        let _ = std::fs::remove_file(&late_tr);

        // Before transcript step 0 is flushed, PreInvocation with empty lastUserInput
        // is provisionally treated as SubagentActivity (and NOT cached).
        let first = serde_json::json!({
            "conversationId": "late-main-race-1",
            "hookEventName": "PreInvocation",
            "cwd": "/workspace/esp32-board",
            "transcriptPath": late_tr.to_str().unwrap(),
            "invocationNum": 0
        })
        .to_string();
        assert!(matches!(
            parse_hook_json(&first).unwrap(),
            NormalizedEvent::SubagentActivity { subagent_id, workspace, .. }
                if subagent_id == "agy:late-main-race-1" && workspace == "esp32-board"
        ));

        // Once step 0 USER_INPUT lands, the same conversation is classified as a normal main session.
        std::fs::write(
            &late_tr,
            "{\"step_index\":0,\"source\":\"USER_EXPLICIT\",\"type\":\"USER_INPUT\",\"content\":\"hi\"}\n",
        )
        .unwrap();
        let second = serde_json::json!({
            "conversationId": "late-main-race-1",
            "hookEventName": "PreInvocation",
            "cwd": "/workspace/esp32-board",
            "transcriptPath": late_tr.to_str().unwrap(),
            "invocationNum": 1
        })
        .to_string();
        assert!(matches!(
            parse_hook_json(&second).unwrap(),
            NormalizedEvent::Thinking { workspace, .. } if workspace == "esp32-board"
        ));

        let _ = std::fs::remove_file(&late_tr);
    }
}
