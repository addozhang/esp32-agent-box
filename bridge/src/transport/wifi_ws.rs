use std::net::SocketAddr;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Arc;

use futures_util::{SinkExt, StreamExt};
use tokio::net::{TcpListener, TcpStream, UdpSocket};
use tokio::sync::{broadcast, mpsc, Mutex};
use tokio_tungstenite::{accept_async, tungstenite::Message};
use tracing::{info, warn};

use crate::protocol::{DeviceMessage, ServerMessage};
use crate::state::StateManager;
use crate::transport::Transport;

pub struct WifiWsTransport {
    tx: broadcast::Sender<String>,
    clients: Arc<AtomicUsize>,
}

impl WifiWsTransport {
    pub fn new(capacity: usize) -> Self {
        let (tx, _) = broadcast::channel(capacity);
        Self {
            tx,
            clients: Arc::new(AtomicUsize::new(0)),
        }
    }

    pub fn subscribe(&self) -> broadcast::Receiver<String> {
        self.tx.subscribe()
    }

    pub fn client_count(&self) -> usize {
        self.clients.load(Ordering::Relaxed)
    }
}

struct WsClientGuard(Arc<AtomicUsize>);

impl WsClientGuard {
    fn enter(counter: Arc<AtomicUsize>) -> Self {
        counter.fetch_add(1, Ordering::Relaxed);
        Self(counter)
    }
}

impl Drop for WsClientGuard {
    fn drop(&mut self) {
        self.0.fetch_sub(1, Ordering::Relaxed);
    }
}

impl Transport for WifiWsTransport {
    fn name(&self) -> &'static str {
        "wifi-ws"
    }

    fn broadcast(&self, msg: &ServerMessage) {
        if let Ok(line) = msg.to_ndjson() {
            let _ = self.tx.send(line);
        }
    }
}

pub async fn run_ws_server(
    ws_port: u16,
    transport: Arc<WifiWsTransport>,
    state: Arc<Mutex<StateManager>>,
    device_tx: mpsc::Sender<DeviceMessage>,
) -> std::io::Result<()> {
    let bind_addr = format!("0.0.0.0:{}", ws_port);
    let listener = TcpListener::bind(&bind_addr).await?;
    info!("WebSocket server listening on ws://{}", bind_addr);

    loop {
        let (stream, peer) = listener.accept().await?;
        let transport_c = Arc::clone(&transport);
        let state_c = Arc::clone(&state);
        let device_tx_c = device_tx.clone();
        tokio::spawn(async move {
            handle_client(stream, peer, transport_c, state_c, device_tx_c).await;
        });
    }
}

async fn handle_client(
    stream: TcpStream,
    peer: SocketAddr,
    transport: Arc<WifiWsTransport>,
    state: Arc<Mutex<StateManager>>,
    device_tx: mpsc::Sender<DeviceMessage>,
) {
    let _ = stream.set_nodelay(true);
    let ws_stream = match accept_async(stream).await {
        Ok(ws) => ws,
        Err(e) => {
            warn!("WS handshake failed from {}: {}", peer, e);
            return;
        }
    };
    info!("ESP32 client connected: {}", peer);
    let _client_guard = WsClientGuard::enter(Arc::clone(&transport.clients));

    let (mut ws_sink, mut ws_source) = ws_stream.split();
    let mut rx = transport.subscribe();

    // Immediately send hello + current state snapshot + sessions list.
    let snapshot = {
        let mgr = state.lock().await;
        mgr.snapshot_messages()
    };
    for msg in snapshot {
        if let Ok(line) = msg.to_ndjson() {
            if ws_sink.send(Message::Text(line.into())).await.is_err() {
                warn!("Failed sending initial snapshot to {}", peer);
                return;
            }
        }
    }

    loop {
        tokio::select! {
            recv = rx.recv() => {
                match recv {
                    Ok(line) => {
                        if ws_sink.send(Message::Text(line.into())).await.is_err() {
                            break;
                        }
                    }
                    Err(broadcast::error::RecvError::Lagged(n)) => {
                        warn!("WS client {} lagged by {} msgs", peer, n);
                    }
                    Err(broadcast::error::RecvError::Closed) => break,
                }
            }
            incoming = ws_source.next() => {
                match incoming {
                    Some(Ok(Message::Text(txt))) => {
                        for line in txt.lines() {
                            let line = line.trim();
                            if line.is_empty() {
                                continue;
                            }
                            if let Ok(dev_msg) = serde_json::from_str::<DeviceMessage>(line) {
                                let _ = device_tx.send(dev_msg).await;
                            }
                        }
                    }
                    Some(Ok(Message::Ping(payload))) => {
                        if ws_sink.send(Message::Pong(payload)).await.is_err() {
                            break;
                        }
                    }
                    Some(Ok(Message::Close(_))) | None => break,
                    Some(Err(e)) => {
                        warn!("WS read error from {}: {}", peer, e);
                        break;
                    }
                    _ => {}
                }
            }
        }
    }

    info!("ESP32 client disconnected: {}", peer);
}

pub async fn run_udp_discovery(discover_port: u16, ws_port: u16) -> std::io::Result<()> {
    let bind_addr = format!("0.0.0.0:{}", discover_port);
    let sock = UdpSocket::bind(&bind_addr).await?;
    let _ = sock.set_broadcast(true);
    info!(
        "UDP discovery responder listening on {} (advertising ws_port={})",
        bind_addr, ws_port
    );

    let reply = format!("{{\"ws_port\":{}}}\n", ws_port);
    let mut buf = [0u8; 256];
    loop {
        match sock.recv_from(&mut buf).await {
            Ok((n, peer)) => {
                let msg = String::from_utf8_lossy(&buf[..n]);
                let trimmed = msg.trim();
                if trimmed == "AGENTBOX_DISCOVER" || trimmed == "AGYBOX_DISCOVER" {
                    let _ = sock.send_to(reply.as_bytes(), peer).await;
                    info!("Discovery ping from {} -> replied ws_port={}", peer, ws_port);
                }
            }
            Err(e) => {
                warn!("UDP discovery recv error: {}", e);
                tokio::time::sleep(std::time::Duration::from_millis(200)).await;
            }
        }
    }
}
