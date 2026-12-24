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
    UsbBye,
}

pub const USB_FRAME_PREFIX: &str = "@@AGB ";

impl ServerMessage {
    pub fn to_ndjson(&self) -> Result<String, serde_json::Error> {
        let mut s = serde_json::to_string(self)?;
        s.push('\n');
        Ok(s)
    }
}

pub fn encode_usb_frame(msg: &ServerMessage) -> Result<String, serde_json::Error> {
    Ok(format!("{}{}", USB_FRAME_PREFIX, msg.to_ndjson()?))
}

pub fn parse_usb_device_line(line: &str) -> Option<DeviceMessage> {
    let trimmed = line.trim_end_matches(&['\r', '\n'][..]);
    let idx = trimmed.find(USB_FRAME_PREFIX)?;
    let json_part = trimmed[idx + USB_FRAME_PREFIX.len()..].trim();
    if json_part.is_empty() {
        return None;
    }
    serde_json::from_str::<DeviceMessage>(json_part).ok()
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
#[serde(tag = "type", rename_all = "snake_case")]
pub enum DeviceMessage {
    DeviceAction {
        action: String,
    },
    Ping,
    UsbHello {
        #[serde(default)]
        app: String,
        #[serde(default)]
        version: String,
    },
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_encode_usb_frame() {
        let msg = ServerMessage::Heartbeat {
            ts: 1700000001,
            tz_offset_s: 28800,
        };
        let frame = encode_usb_frame(&msg).unwrap();
        assert!(frame.starts_with(USB_FRAME_PREFIX));
        assert!(frame.ends_with('\n'));
        assert!(frame.contains("\"type\":\"heartbeat\""));
    }

    #[test]
    fn test_parse_usb_device_line() {
        assert_eq!(
            parse_usb_device_line(
                "@@AGB {\"type\":\"usb_hello\",\"app\":\"AgentBox\",\"version\":\"0.1.0\"}\r\n"
            ),
            Some(DeviceMessage::UsbHello {
                app: "AgentBox".to_string(),
                version: "0.1.0".to_string(),
            })
        );
        // Leading ESP_LOG noise on the same line should still be tolerated
        assert_eq!(
            parse_usb_device_line(
                "I (1234) tag: noisy@@AGB {\"type\":\"device_action\",\"action\":\"next_session\"}\n"
            ),
            Some(DeviceMessage::DeviceAction {
                action: "next_session".to_string(),
            })
        );
        // Pure ESP_LOG line must be ignored
        assert_eq!(
            parse_usb_device_line("I (1234) net_mgr: Wi-Fi connected\n"),
            None
        );
        // Invalid JSON after prefix must be ignored
        assert_eq!(parse_usb_device_line("@@AGB {broken"), None);
    }
}
