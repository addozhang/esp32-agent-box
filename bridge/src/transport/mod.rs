pub mod usb_serial;
pub mod wifi_ws;

use std::sync::Arc;

use serde_json::{json, Value};

use crate::protocol::ServerMessage;
use crate::transport::usb_serial::UsbSerialTransport;
use crate::transport::wifi_ws::WifiWsTransport;

/// Transport abstraction allowing Wi-Fi WebSocket and USB Serial to operate together.
pub trait Transport: Send + Sync {
    fn name(&self) -> &'static str;
    fn broadcast(&self, msg: &ServerMessage);
}

pub struct TransportHub {
    pub wifi: Arc<WifiWsTransport>,
    pub usb: Arc<UsbSerialTransport>,
}

impl TransportHub {
    pub fn new(wifi: Arc<WifiWsTransport>, usb: Arc<UsbSerialTransport>) -> Self {
        Self { wifi, usb }
    }

    pub fn status_json(&self) -> Value {
        json!({
            "wifi_ws_clients": self.wifi.client_count(),
            "usb_port": self.usb.connected_port(),
            "usb_paused": self.usb.is_paused(),
        })
    }
}

impl Transport for TransportHub {
    fn name(&self) -> &'static str {
        "wifi-ws+usb-serial"
    }

    fn broadcast(&self, msg: &ServerMessage) {
        self.wifi.broadcast(msg);
        self.usb.broadcast(msg);
    }
}
