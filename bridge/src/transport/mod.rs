pub mod wifi_ws;

use crate::protocol::ServerMessage;

/// Transport abstraction so M3 USB Serial CDC can drop in alongside Wi-Fi WebSocket.
pub trait Transport: Send + Sync {
    fn name(&self) -> &'static str;
    fn broadcast(&self, msg: &ServerMessage);
}
