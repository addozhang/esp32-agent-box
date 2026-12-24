use std::collections::HashMap;
use std::io::{self, Read};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex as StdMutex};
use std::time::{Duration, Instant};

use serialport::{SerialPort, SerialPortType};
use tokio::runtime::Handle;
use tokio::sync::{broadcast, mpsc, Mutex};
use tracing::{debug, info, warn};

use crate::protocol::{encode_usb_frame, parse_usb_device_line, DeviceMessage, ServerMessage};
use crate::state::StateManager;
use crate::transport::Transport;

pub const ESPRESSIF_VID: u16 = 0x303A;
pub const ESPRESSIF_USJ_PID: u16 = 0x1001;

const HANDSHAKE_TIMEOUT: Duration = Duration::from_millis(3500);
const REJECT_BACKOFF: Duration = Duration::from_secs(10);
const WRITE_CHUNK_BYTES: usize = 512;

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum UsbMode {
    Auto,
    Off,
    Path(String),
}

impl UsbMode {
    pub fn parse(raw: &str) -> Self {
        let trimmed = raw.trim();
        if trimmed.is_empty() || trimmed.eq_ignore_ascii_case("auto") {
            Self::Auto
        } else if trimmed.eq_ignore_ascii_case("off")
            || trimmed.eq_ignore_ascii_case("none")
            || trimmed.eq_ignore_ascii_case("disabled")
        {
            Self::Off
        } else {
            Self::Path(trimmed.to_string())
        }
    }
}

pub struct UsbSerialTransport {
    tx: broadcast::Sender<String>,
    paused: Arc<AtomicBool>,
    connected_port: Arc<StdMutex<Option<String>>>,
}

impl UsbSerialTransport {
    pub fn new(capacity: usize) -> Self {
        let (tx, _) = broadcast::channel(capacity);
        Self {
            tx,
            paused: Arc::new(AtomicBool::new(false)),
            connected_port: Arc::new(StdMutex::new(None)),
        }
    }

    pub fn subscribe(&self) -> broadcast::Receiver<String> {
        self.tx.subscribe()
    }

    pub fn set_paused(&self, paused: bool) {
        self.paused.store(paused, Ordering::SeqCst);
        if paused {
            self.set_connected_port(None);
        }
    }

    pub fn is_paused(&self) -> bool {
        self.paused.load(Ordering::SeqCst)
    }

    pub fn connected_port(&self) -> Option<String> {
        self.connected_port.lock().ok().and_then(|g| g.clone())
    }

    fn set_connected_port(&self, port: Option<String>) {
        if let Ok(mut g) = self.connected_port.lock() {
            *g = port;
        }
    }
}

impl Transport for UsbSerialTransport {
    fn name(&self) -> &'static str {
        "usb-serial"
    }

    fn broadcast(&self, msg: &ServerMessage) {
        if let Ok(frame) = encode_usb_frame(msg) {
            let _ = self.tx.send(frame);
        }
    }
}

pub fn spawn_usb_worker(
    mode: UsbMode,
    transport: Arc<UsbSerialTransport>,
    state: Arc<Mutex<StateManager>>,
    device_tx: mpsc::Sender<DeviceMessage>,
) {
    if mode == UsbMode::Off {
        info!("USB serial transport disabled (--usb off)");
        return;
    }

    let rt_handle = Handle::current();
    std::thread::Builder::new()
        .name("usb-serial-worker".to_string())
        .spawn(move || {
            info!("USB serial worker started (mode={:?})", mode);
            run_usb_loop(mode, transport, state, device_tx, rt_handle);
        })
        .expect("failed to spawn usb-serial-worker thread");
}

fn discover_candidates(mode: &UsbMode) -> Vec<String> {
    match mode {
        UsbMode::Off => Vec::new(),
        UsbMode::Path(path) => vec![path.clone()],
        UsbMode::Auto => {
            let mut ports = Vec::new();
            if let Ok(list) = serialport::available_ports() {
                for p in list {
                    // On macOS always prefer callout device /dev/cu.*; /dev/tty.* blocks on DCD.
                    if p.port_name.starts_with("/dev/tty.") {
                        continue;
                    }
                    if let SerialPortType::UsbPort(info) = p.port_type {
                        if info.vid == ESPRESSIF_VID && info.pid == ESPRESSIF_USJ_PID {
                            ports.push(p.port_name);
                        }
                    }
                }
            }
            ports.sort();
            ports
        }
    }
}

fn write_usb_frame(port: &mut dyn SerialPort, frame: &str) -> io::Result<()> {
    let bytes = frame.as_bytes();
    for chunk in bytes.chunks(WRITE_CHUNK_BYTES) {
        port.write_all(chunk)?;
        port.flush()?;
        if bytes.len() > WRITE_CHUNK_BYTES {
            std::thread::sleep(Duration::from_millis(8));
        }
    }
    Ok(())
}

fn send_snapshot(
    port: &mut dyn SerialPort,
    state: &Arc<Mutex<StateManager>>,
    rt_handle: &Handle,
) -> io::Result<()> {
    let snapshot = rt_handle.block_on(async {
        let mgr = state.lock().await;
        mgr.snapshot_messages()
    });
    for msg in snapshot {
        if let Ok(frame) = encode_usb_frame(&msg) {
            write_usb_frame(port, &frame)?;
        }
    }
    Ok(())
}

fn push_line_bytes(buf: &mut Vec<u8>, incoming: &[u8], mut on_line: impl FnMut(&str)) {
    for &b in incoming {
        if b == b'\n' {
            if !buf.is_empty() {
                let line = String::from_utf8_lossy(buf).into_owned();
                buf.clear();
                on_line(&line);
            }
        } else if buf.len() < 4096 {
            buf.push(b);
        } else {
            // Drop overly long noise line (e.g. garbled log burst)
            buf.clear();
        }
    }
}

fn run_usb_loop(
    mode: UsbMode,
    transport: Arc<UsbSerialTransport>,
    state: Arc<Mutex<StateManager>>,
    device_tx: mpsc::Sender<DeviceMessage>,
    rt_handle: Handle,
) {
    let mut rejected_until: HashMap<String, Instant> = HashMap::new();

    loop {
        if transport.is_paused() {
            transport.set_connected_port(None);
            std::thread::sleep(Duration::from_millis(200));
            continue;
        }

        let now = Instant::now();
        rejected_until.retain(|_, until| *until > now);

        let candidates = discover_candidates(&mode);
        let mut connected_any = false;

        for port_name in candidates {
            if transport.is_paused() {
                break;
            }
            if rejected_until.contains_key(&port_name) {
                continue;
            }

            // Do NOT set dtr_on_open(false) on macOS: macOS defaults DTR=1,RTS=1 (safe),
            // whereas clearing DTR while RTS=1 triggers the ESP32-S3 USB-Serial/JTAG EN reset!
            let mut port = match serialport::new(&port_name, 115_200)
                .timeout(Duration::from_millis(80))
                .open()
            {
                Ok(p) => p,
                Err(e) => {
                    debug!("USB open failed on {}: {}", port_name, e);
                    rejected_until.insert(port_name, Instant::now() + Duration::from_secs(3));
                    continue;
                }
            };

            // Passive handshake: wait up to 3.5s for AgentBox usb_hello before transmitting.
            let deadline = Instant::now() + HANDSHAKE_TIMEOUT;
            let mut line_buf = Vec::with_capacity(512);
            let mut read_buf = [0u8; 256];
            let mut hello_info: Option<(String, String)> = None;
            let mut io_failed = false;

            while Instant::now() < deadline && !transport.is_paused() {
                match port.read(&mut read_buf) {
                    Ok(n) if n > 0 => {
                        push_line_bytes(&mut line_buf, &read_buf[..n], |line| {
                            if hello_info.is_some() {
                                return;
                            }
                            if let Some(DeviceMessage::UsbHello { app, version }) =
                                parse_usb_device_line(line)
                            {
                                if app.is_empty() || app.eq_ignore_ascii_case("AgentBox") {
                                    hello_info = Some((app, version));
                                }
                            }
                        });
                        if hello_info.is_some() {
                            break;
                        }
                    }
                    Ok(_) => {}
                    Err(ref e) if e.kind() == io::ErrorKind::TimedOut => {}
                    Err(e) => {
                        debug!("USB handshake read error on {}: {}", port_name, e);
                        io_failed = true;
                        break;
                    }
                }
            }

            if transport.is_paused() {
                break;
            }

            let Some((app, version)) = hello_info else {
                if !io_failed {
                    debug!(
                        "USB port {} did not send AgentBox usb_hello within {:?}, backing off",
                        port_name, HANDSHAKE_TIMEOUT
                    );
                }
                rejected_until.insert(port_name, Instant::now() + REJECT_BACKOFF);
                continue;
            };

            connected_any = true;
            let label_app = if app.is_empty() { "AgentBox" } else { &app };
            let label_ver = if version.is_empty() { "unknown" } else { &version };
            info!(
                "ESP32 USB connected: {} ({} v{})",
                port_name, label_app, label_ver
            );
            transport.set_connected_port(Some(port_name.clone()));

            // Subscribe BEFORE reading snapshot so no concurrent event is dropped.
            let mut rx = transport.subscribe();
            if let Err(e) = send_snapshot(&mut *port, &state, &rt_handle) {
                warn!("USB failed sending initial snapshot to {}: {}", port_name, e);
                transport.set_connected_port(None);
                continue;
            }

            let mut needs_snapshot = false;
            while !transport.is_paused() {
                let mut write_failed = false;
                loop {
                    match rx.try_recv() {
                        Ok(frame) => {
                            if let Err(e) = write_usb_frame(&mut *port, &frame) {
                                warn!("USB write error on {}: {}", port_name, e);
                                write_failed = true;
                                break;
                            }
                        }
                        Err(broadcast::error::TryRecvError::Empty) => break,
                        Err(broadcast::error::TryRecvError::Lagged(n)) => {
                            warn!("USB client {} lagged by {} msgs", port_name, n);
                        }
                        Err(broadcast::error::TryRecvError::Closed) => {
                            write_failed = true;
                            break;
                        }
                    }
                }
                if write_failed {
                    break;
                }

                if needs_snapshot {
                    needs_snapshot = false;
                    if let Err(e) = send_snapshot(&mut *port, &state, &rt_handle) {
                        warn!("USB re-snapshot error on {}: {}", port_name, e);
                        break;
                    }
                }

                match port.read(&mut read_buf) {
                    Ok(n) if n > 0 => {
                        push_line_bytes(&mut line_buf, &read_buf[..n], |line| {
                            if let Some(msg) = parse_usb_device_line(line) {
                                match msg {
                                    DeviceMessage::UsbHello { .. } => {
                                        // Board likely rebooted with cable attached; re-sync.
                                        needs_snapshot = true;
                                    }
                                    other => {
                                        let _ = device_tx.try_send(other);
                                    }
                                }
                            }
                        });
                    }
                    Ok(_) => {}
                    Err(ref e) if e.kind() == io::ErrorKind::TimedOut => {}
                    Err(e) => {
                        info!("ESP32 USB read error/disconnected on {}: {}", port_name, e);
                        break;
                    }
                }
            }

            if transport.is_paused() {
                if let Ok(bye) = encode_usb_frame(&ServerMessage::UsbBye) {
                    let _ = write_usb_frame(&mut *port, &bye);
                }
            }
            drop(port);
            transport.set_connected_port(None);
            info!("ESP32 USB disconnected: {}", port_name);
            break;
        }

        if !connected_any {
            std::thread::sleep(Duration::from_millis(800));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_usb_mode_parse() {
        assert_eq!(UsbMode::parse("auto"), UsbMode::Auto);
        assert_eq!(UsbMode::parse("AUTO"), UsbMode::Auto);
        assert_eq!(UsbMode::parse(""), UsbMode::Auto);
        assert_eq!(UsbMode::parse("off"), UsbMode::Off);
        assert_eq!(UsbMode::parse("none"), UsbMode::Off);
        assert_eq!(
            UsbMode::parse("/dev/cu.usbmodem1234"),
            UsbMode::Path("/dev/cu.usbmodem1234".to_string())
        );
    }

    #[test]
    fn test_push_line_bytes_handles_noise_and_split() {
        let mut buf = Vec::new();
        let mut lines = Vec::new();
        push_line_bytes(&mut buf, b"I (10) tag: hi\r\n@@AGB {\"type\":", |l| {
            lines.push(l.to_string())
        });
        push_line_bytes(&mut buf, b"\"ping\"}\n", |l| lines.push(l.to_string()));
        assert_eq!(lines.len(), 2);
        assert_eq!(parse_usb_device_line(&lines[0]), None);
        assert_eq!(parse_usb_device_line(&lines[1]), Some(DeviceMessage::Ping));
    }
}
