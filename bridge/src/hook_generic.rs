use serde::Deserialize;
use serde_json::Value;

use crate::hook_agy::{basename, namespaced_ids, truncate_ascii, NormalizedEvent};

#[derive(Debug, Clone, Deserialize)]
struct GenericEnvelope {
    harness: String,
    event: String,
    #[serde(default)]
    session_id: String,
    #[serde(default)]
    workspace: String,
    #[serde(default)]
    cwd: String,
    #[serde(default)]
    title: String,
    #[serde(default)]
    model: String,
    #[serde(default)]
    tool: String,
    #[serde(default)]
    arg: String,
    #[serde(default)]
    summary: String,
    #[serde(default)]
    error: String,
    #[serde(default)]
    invocation_num: u32,
}

fn clean_harness(raw: &str) -> String {
    let cleaned: String = raw
        .trim()
        .to_ascii_lowercase()
        .chars()
        .filter(|c| c.is_ascii_alphanumeric() || *c == '-' || *c == '_')
        .take(8)
        .collect();
    if cleaned.is_empty() {
        "ext".to_string()
    } else {
        cleaned
    }
}

pub fn parse_generic_value(v: &Value) -> NormalizedEvent {
    let env: GenericEnvelope = match serde_json::from_value(v.clone()) {
        Ok(e) => e,
        Err(_) => return NormalizedEvent::Ignore,
    };

    let harness = clean_harness(&env.harness);
    let (session_id, full_id) = namespaced_ids(&harness, &env.session_id);
    let workspace = if !env.workspace.trim().is_empty() {
        truncate_ascii(&env.workspace, 28)
    } else {
        let from_cwd = basename(&env.cwd);
        if !from_cwd.is_empty() {
            truncate_ascii(&from_cwd, 28)
        } else {
            harness.clone()
        }
    };
    let title_hint = truncate_ascii(&env.title, 64);
    let explicit_title = !title_hint.is_empty();
    let model = if env.model.trim().is_empty() {
        harness.clone()
    } else {
        truncate_ascii(&env.model, 24)
    };

    match env.event.trim().to_ascii_lowercase().as_str() {
        "session_start" => NormalizedEvent::SessionStart {
            harness,
            session_id,
            full_id,
            workspace,
            title_hint,
            explicit_title,
            model,
        },
        "thinking" => NormalizedEvent::Thinking {
            harness,
            session_id,
            full_id,
            workspace,
            title_hint,
            explicit_title,
            model,
            invocation_num: env.invocation_num,
        },
        "tool_start" => NormalizedEvent::ToolStart {
            harness,
            session_id,
            full_id,
            workspace,
            title_hint,
            explicit_title,
            model,
            tool: if env.tool.trim().is_empty() {
                "tool".to_string()
            } else {
                truncate_ascii(&env.tool, 24)
            },
            arg: truncate_ascii(&env.arg, 42),
        },
        "tool_error" => {
            let err = if !env.error.trim().is_empty() {
                truncate_ascii(&env.error, 48)
            } else if !env.summary.trim().is_empty() {
                truncate_ascii(&env.summary, 48)
            } else {
                "tool error".to_string()
            };
            NormalizedEvent::ToolError {
                harness,
                session_id,
                full_id,
                workspace,
                title_hint,
                explicit_title,
                model,
                tool: if env.tool.trim().is_empty() {
                    "tool".to_string()
                } else {
                    truncate_ascii(&env.tool, 24)
                },
                error: err,
            }
        }
        "done" => NormalizedEvent::Done {
            harness,
            session_id,
            full_id,
            workspace,
            title_hint,
            explicit_title,
            model,
            summary: if env.summary.trim().is_empty() {
                "COMPLETED".to_string()
            } else {
                truncate_ascii(&env.summary, 36)
            },
        },
        "error" => {
            let msg = if !env.error.trim().is_empty() {
                truncate_ascii(&env.error, 48)
            } else if !env.summary.trim().is_empty() {
                truncate_ascii(&env.summary, 48)
            } else {
                "ERROR".to_string()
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
        }
        "canceled" | "cancelled" => NormalizedEvent::Canceled {
            harness,
            session_id,
            full_id,
            workspace,
            title_hint,
            explicit_title,
            model,
        },
        "waiting_subtask" => NormalizedEvent::WaitingSubtask {
            harness,
            session_id,
            full_id,
            workspace,
            title_hint,
            explicit_title,
            model,
        },
        "title_update" => {
            if title_hint.is_empty() {
                NormalizedEvent::Ignore
            } else {
                NormalizedEvent::TitleUpdate {
                    harness,
                    session_id,
                    full_id,
                    title: title_hint,
                }
            }
        }
        _ => NormalizedEvent::Ignore,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::hook_agy::parse_socket_line;

    #[test]
    fn test_generic_dsh_lifecycle_events() {
        let thinking = parse_socket_line(
            r#"{"harness":"dsh","event":"thinking","session_id":"abc123456789xyz","cwd":"/workspace/demo-app","model":"deepseek-chat","invocation_num":2}"#,
        )
        .unwrap();
        assert!(thinking.ls_addr.is_none());
        assert!(thinking.csrf.is_none());
        assert!(matches!(
            thinking.event,
            NormalizedEvent::Thinking {
                ref harness,
                ref session_id,
                ref full_id,
                ref workspace,
                ref model,
                invocation_num: 2,
                explicit_title: false,
                ..
            } if harness == "dsh" && session_id == "dsh:abc123456789" && full_id == "dsh:abc123456789xyz" && workspace == "demo-app" && model == "deepseek-chat"
        ));

        let tool = parse_socket_line(
            r#"{"harness":"dsh","event":"tool_start","session_id":"s1","workspace":"my-repo","title":"Refactor API","tool":"bash","arg":"cargo test"}"#,
        )
        .unwrap();
        assert!(matches!(
            tool.event,
            NormalizedEvent::ToolStart {
                ref session_id,
                ref workspace,
                ref title_hint,
                explicit_title: true,
                ref tool,
                ref arg,
                ..
            } if session_id == "dsh:s1" && workspace == "my-repo" && title_hint == "Refactor API" && tool == "bash" && arg == "cargo test"
        ));

        let title = parse_socket_line(
            r#"{"harness":"dsh","event":"title_update","session_id":"s1","title":"重构认证模块"}"#,
        )
        .unwrap();
        assert!(matches!(
            title.event,
            NormalizedEvent::TitleUpdate {
                ref harness,
                ref session_id,
                ref full_id,
                ref title,
            } if harness == "dsh" && session_id == "dsh:s1" && full_id == "dsh:s1" && title == "重构认证模块"
        ));

        let cancel = parse_socket_line(
            r#"{"harness":"dsh","event":"canceled","session_id":"s1","workspace":"my-repo"}"#,
        )
        .unwrap();
        assert!(matches!(cancel.event, NormalizedEvent::Canceled { .. }));

        let err = parse_socket_line(
            r#"{"harness":"dsh","event":"error","session_id":"s1","error":"rate limit"}"#,
        )
        .unwrap();
        assert!(matches!(err.event, NormalizedEvent::Error { ref summary, .. } if summary == "rate limit"));

        let done = parse_socket_line(
            r#"{"harness":"dsh","event":"done","session_id":"s1","summary":"completed"}"#,
        )
        .unwrap();
        assert!(matches!(done.event, NormalizedEvent::Done { ref summary, .. } if summary == "completed"));
    }
}
