mod agy_api;
mod hook_agy;
mod hook_generic;
mod protocol;
mod state;
mod title_render;
mod transport;

use std::io::{Read, Write};
use std::os::unix::net::UnixStream;
use std::path::Path;
use std::sync::Arc;
use std::time::Duration;

use clap::{Parser, Subcommand};
use serde_json::{json, Value};
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
use tokio::net::UnixListener;
use tokio::sync::{mpsc, Mutex};
use tracing::{info, warn};

use crate::agy_api::fetch_conversation_title;
use crate::hook_agy::parse_socket_line;
use crate::protocol::{DeviceMessage, ServerMessage};
use crate::state::{now_ts_and_tz, StateManager};
use crate::transport::usb_serial::{spawn_usb_worker, UsbMode, UsbSerialTransport};
use crate::transport::wifi_ws::{run_udp_discovery, run_ws_server, WifiWsTransport};
use crate::transport::{Transport, TransportHub};

#[derive(Parser)]
#[command(name = "agent-box-bridge", version, about = "Coding-agent bridge for ATK-DNESP32S3-BOX")]
struct Cli {
    #[command(subcommand)]
    cmd: Command,
}

#[derive(Subcommand)]
enum Command {
    /// Run background daemon (Unix socket + Wi-Fi WebSocket + UDP discovery + USB serial)
    Daemon {
        #[arg(long, default_value_t = 8787)]
        ws_port: u16,
        #[arg(long, default_value_t = 8788)]
        discover_port: u16,
        #[arg(long, default_value = "/tmp/agent-box-bridge.sock")]
        socket: String,
        #[arg(long, default_value_t = 30)]
        done_hold_secs: u64,
        /// USB serial mode: auto | off | /dev/cu.usbmodemXXXX
        #[arg(long, default_value = "auto")]
        usb: String,
    },
    /// Control USB serial transport on the running daemon (pause/resume for flashing)
    Usb {
        /// One of: pause, resume, status
        action: String,
        #[arg(long, default_value = "/tmp/agent-box-bridge.sock")]
        socket: String,
    },
    /// Antigravity hook handler: reads stdin JSON, forwards over Unix socket, prints {}
    Hook {
        #[arg(long, default_value = "/tmp/agent-box-bridge.sock")]
        socket: String,
    },
    /// Query active/total sessions from the running daemon
    Status {
        #[arg(long, default_value = "/tmp/agent-box-bridge.sock")]
        socket: String,
        #[arg(long)]
        json: bool,
    },
    /// Send a simulated lifecycle state to the running daemon for quick hardware testing
    Sim {
        /// One of: idle, thinking, tool, done, error
        state: String,
        #[arg(long, default_value = "esp32-board")]
        workspace: String,
        #[arg(long)]
        title: Option<String>,
        #[arg(long, default_value = "run_command")]
        tool: String,
        #[arg(long, default_value = "cargo test")]
        arg: String,
        #[arg(long, default_value = "sim-1")]
        session: String,
        #[arg(long, default_value = "Gemini Neon")]
        model: String,
        #[arg(long, default_value = "/tmp/agent-box-bridge.sock")]
        socket: String,
    },
}

#[derive(Default)]
struct LsCreds {
    addr: String,
    csrf: String,
}

fn send_unix_line(socket_path: &str, line: &str) {
    let mut stream = match UnixStream::connect(socket_path) {
        Ok(s) => s,
        Err(_) => return,
    };
    let _ = stream.set_write_timeout(Some(Duration::from_millis(30)));
    let _ = stream.write_all(line.as_bytes());
    if !line.ends_with('\n') {
        let _ = stream.write_all(b"\n");
    }
    let _ = stream.flush();
}

fn run_hook(socket_path: &str) {
    let mut buf = String::new();
    if std::io::stdin().read_to_string(&mut buf).is_ok() {
        let trimmed = buf.trim();
        if !trimmed.is_empty() {
            let ls_addr = std::env::var("ANTIGRAVITY_LS_ADDRESS").unwrap_or_default();
            let csrf = std::env::var("ANTIGRAVITY_CSRF_TOKEN").unwrap_or_default();
            let out_line = if !ls_addr.is_empty() && !csrf.is_empty() {
                if let Ok(payload) = serde_json::from_str::<Value>(trimmed) {
                    json!({
                        "payload": payload,
                        "ls_addr": ls_addr,
                        "csrf": csrf,
                    })
                    .to_string()
                } else {
                    trimmed.lines().map(|l| l.trim()).collect::<Vec<_>>().join(" ")
                }
            } else {
                trimmed.lines().map(|l| l.trim()).collect::<Vec<_>>().join(" ")
            };
            send_unix_line(socket_path, &out_line);
        }
    }
    // Antigravity expects strict JSON on stdout; always fail open with {}.
    print!("{{}}");
    let _ = std::io::stdout().flush();
}

fn run_status(socket_path: &str, as_json: bool) {
    let mut stream = match UnixStream::connect(socket_path) {
        Ok(s) => s,
        Err(e) => {
            eprintln!("Daemon not reachable at {}: {}", socket_path, e);
            std::process::exit(1);
        }
    };
    let _ = stream.set_write_timeout(Some(Duration::from_millis(500)));
    let _ = stream.set_read_timeout(Some(Duration::from_millis(500)));
    if stream.write_all(b"{\"__cmd\":\"status\"}\n").is_err() || stream.flush().is_err() {
        eprintln!("Failed sending status query");
        std::process::exit(1);
    }
    let mut resp = String::new();
    if let Err(e) = stream.read_to_string(&mut resp) {
        eprintln!("Failed reading status response: {}", e);
        std::process::exit(1);
    }
    let trimmed = resp.trim();
    if as_json {
        println!("{}", trimmed);
        return;
    }
    let val: Value = match serde_json::from_str(trimmed) {
        Ok(v) => v,
        Err(e) => {
            eprintln!("Invalid status JSON ({}): {}", e, trimmed);
            std::process::exit(1);
        }
    };
    if let Some(tr) = val.get("transport") {
        let ws_clients = tr.get("wifi_ws_clients").and_then(|v| v.as_u64()).unwrap_or(0);
        let usb_paused = tr.get("usb_paused").and_then(|v| v.as_bool()).unwrap_or(false);
        let usb_desc = if usb_paused {
            "paused".to_string()
        } else if let Some(port) = tr.get("usb_port").and_then(|v| v.as_str()) {
            port.to_string()
        } else {
            "idle".to_string()
        };
        let ws_label = if ws_clients == 1 { "client" } else { "clients" };
        println!(
            "Transport: USB ({}) | Wi-Fi WS ({} {})",
            usb_desc, ws_clients, ws_label
        );
    }
    let running = val.get("running_count").and_then(|v| v.as_u64()).unwrap_or(0);
    let total = val.get("total_count").and_then(|v| v.as_u64()).unwrap_or(0);
    println!("Active: {} / Total: {}", running, total);
    if let Some(arr) = val.get("sessions").and_then(|v| v.as_array()) {
        for (i, s) in arr.iter().enumerate() {
            let mark = if s.get("active").and_then(|v| v.as_bool()).unwrap_or(false) { "*" } else { " " };
            let harness = s.get("harness").and_then(|v| v.as_str()).unwrap_or("agy");
            let st = s.get("status").and_then(|v| v.as_str()).unwrap_or("idle");
            let ws = s.get("workspace").and_then(|v| v.as_str()).unwrap_or("-");
            let title = s.get("title").and_then(|v| v.as_str()).unwrap_or("-");
            let tools = s.get("tools_count").and_then(|v| v.as_u64()).unwrap_or(0);
            let elapsed_s = s.get("elapsed_ms").and_then(|v| v.as_u64()).unwrap_or(0) / 1000;
            println!(
                "{}[{}] [{:<3}] {:<8} {:<14} T:{:<3} {:02}:{:02}  {}",
                mark, i + 1, harness, st, ws, tools, elapsed_s / 60, elapsed_s % 60, title
            );
        }
    }
}

#[allow(clippy::too_many_arguments)]
fn run_sim(
    state_name: &str,
    workspace: &str,
    title: Option<&str>,
    tool: &str,
    arg: &str,
    session: &str,
    model: &str,
    socket_path: &str,
) {
    let cwd = format!("/workspace/{}", workspace);
    let mut payload = match state_name.to_lowercase().as_str() {
        "idle" => json!({
            "conversationId": session,
            "hookEventName": "SessionStart",
            "cwd": cwd,
            "modelName": model
        }),
        "thinking" => json!({
            "conversationId": session,
            "hookEventName": "PreInvocation",
            "cwd": cwd,
            "modelName": model,
            "invocationNum": 0
        }),
        "tool" => json!({
            "conversationId": session,
            "hookEventName": "PreToolUse",
            "cwd": cwd,
            "modelName": model,
            "toolCall": {
                "id": "sim_tool_1",
                "name": tool,
                "args": { "CommandLine": arg }
            }
        }),
        "done" => json!({
            "conversationId": session,
            "hookEventName": "Stop",
            "cwd": cwd,
            "modelName": model,
            "terminationReason": "NO_TOOL_CALL"
        }),
        "error" => json!({
            "conversationId": session,
            "hookEventName": "Stop",
            "cwd": cwd,
            "modelName": model,
            "terminationReason": "ERROR",
            "error": "exit status 1"
        }),
        other => {
            eprintln!("Unknown state '{}'. Use: idle | thinking | tool | done | error", other);
            std::process::exit(1);
        }
    };

    if let Some(t) = title {
        if let Some(obj) = payload.as_object_mut() {
            obj.insert("title".to_string(), Value::String(t.to_string()));
        }
    }

    let line = payload.to_string();
    let mut stream = match UnixStream::connect(socket_path) {
        Ok(s) => s,
        Err(e) => {
            eprintln!("Failed to connect to daemon socket {}: {}", socket_path, e);
            std::process::exit(1);
        }
    };
    stream.set_write_timeout(Some(Duration::from_millis(200))).ok();
    stream.write_all(line.as_bytes()).unwrap();
    stream.write_all(b"\n").unwrap();
    stream.flush().unwrap();
    println!(
        "Simulated '{}' for workspace '{}'{}",
        state_name,
        workspace,
        title.map(|t| format!(" (title='{}')", t)).unwrap_or_default()
    );
}

fn run_usb_cmd(action: &str, socket_path: &str) {
    let cmd = match action.to_lowercase().as_str() {
        "pause" => "usb_pause",
        "resume" => "usb_resume",
        "status" => "usb_status",
        other => {
            eprintln!("Unknown usb action '{}'. Use: pause | resume | status", other);
            std::process::exit(1);
        }
    };
    let mut stream = match UnixStream::connect(socket_path) {
        Ok(s) => s,
        Err(e) => {
            eprintln!("Daemon not reachable at {}: {}", socket_path, e);
            std::process::exit(1);
        }
    };
    let _ = stream.set_write_timeout(Some(Duration::from_millis(500)));
    let _ = stream.set_read_timeout(Some(Duration::from_millis(1000)));
    let req = format!("{{\"__cmd\":\"{}\"}}\n", cmd);
    if stream.write_all(req.as_bytes()).is_err() || stream.flush().is_err() {
        eprintln!("Failed sending {} command", cmd);
        std::process::exit(1);
    }
    let mut resp = String::new();
    if let Err(e) = stream.read_to_string(&mut resp) {
        eprintln!("Failed reading response: {}", e);
        std::process::exit(1);
    }
    println!("{}", resp.trim());
}

async fn run_daemon(
    ws_port: u16,
    discover_port: u16,
    socket_path: String,
    done_hold_secs: u64,
    usb: String,
) -> std::io::Result<()> {
    tracing_subscriber::fmt()
        .with_env_filter(
            tracing_subscriber::EnvFilter::try_from_default_env()
                .unwrap_or_else(|_| tracing_subscriber::EnvFilter::new("info")),
        )
        .init();

    if Path::new(&socket_path).exists() {
        let _ = std::fs::remove_file(&socket_path);
    }
    let uds = UnixListener::bind(&socket_path)?;
    info!("Unix hook socket listening on {}", socket_path);

    let init_creds = LsCreds {
        addr: std::env::var("ANTIGRAVITY_LS_ADDRESS").unwrap_or_default(),
        csrf: std::env::var("ANTIGRAVITY_CSRF_TOKEN").unwrap_or_default(),
    };
    if !init_creds.addr.is_empty() && !init_creds.csrf.is_empty() {
        info!("Antigravity LS title lookup enabled (addr={})", init_creds.addr);
    }
    let creds = Arc::new(Mutex::new(init_creds));

    let state = Arc::new(Mutex::new(StateManager::new(done_hold_secs)));
    let wifi_transport = Arc::new(WifiWsTransport::new(64));
    let usb_transport = Arc::new(UsbSerialTransport::new(64));
    let transport = Arc::new(TransportHub::new(
        Arc::clone(&wifi_transport),
        Arc::clone(&usb_transport),
    ));
    let (device_tx, mut device_rx) = mpsc::channel::<DeviceMessage>(32);

    // Spawn WebSocket server
    {
        let transport_c = Arc::clone(&wifi_transport);
        let state_c = Arc::clone(&state);
        let device_tx_c = device_tx.clone();
        tokio::spawn(async move {
            if let Err(e) = run_ws_server(ws_port, transport_c, state_c, device_tx_c).await {
                warn!("WebSocket server exited: {}", e);
            }
        });
    }

    // Spawn USB Serial hotplug worker
    spawn_usb_worker(
        UsbMode::parse(&usb),
        Arc::clone(&usb_transport),
        Arc::clone(&state),
        device_tx.clone(),
    );

    // Spawn UDP discovery responder
    tokio::spawn(async move {
        if let Err(e) = run_udp_discovery(discover_port, ws_port).await {
            warn!("UDP discovery exited: {}", e);
        }
    });

    // Spawn device action handler
    {
        let state_c = Arc::clone(&state);
        let transport_c = Arc::clone(&transport);
        tokio::spawn(async move {
            while let Some(msg) = device_rx.recv().await {
                match msg {
                    DeviceMessage::DeviceAction { action } => {
                        info!("Device action: {}", action);
                        let outgoing = {
                            let mut mgr = state_c.lock().await;
                            mgr.handle_device_action(&action)
                        };
                        for out in outgoing {
                            transport_c.broadcast(&out);
                        }
                    }
                    DeviceMessage::Ping => {
                        let (ts, tz_offset_s) = now_ts_and_tz();
                        transport_c.broadcast(&ServerMessage::Heartbeat { ts, tz_offset_s });
                    }
                    DeviceMessage::UsbHello { .. } => {}
                }
            }
        });
    }

    // Spawn periodic 1s tick (done/error auto-return to Idle + 15s heartbeat)
    {
        let state_c = Arc::clone(&state);
        let transport_c = Arc::clone(&transport);
        tokio::spawn(async move {
            let mut interval = tokio::time::interval(Duration::from_secs(1));
            let mut tick_count: u64 = 0;
            loop {
                interval.tick().await;
                tick_count = tick_count.wrapping_add(1);
                let outgoing = {
                    let mut mgr = state_c.lock().await;
                    mgr.tick()
                };
                for out in outgoing {
                    transport_c.broadcast(&out);
                }
                if tick_count % 15 == 0 {
                    let (ts, tz_offset_s) = now_ts_and_tz();
                    transport_c.broadcast(&ServerMessage::Heartbeat { ts, tz_offset_s });
                }
            }
        });
    }

    info!("agent-box-bridge daemon ready (transport={})", transport.name());

    // Accept hook events over Unix domain socket
    loop {
        match uds.accept().await {
            Ok((stream, _)) => {
                let state_c = Arc::clone(&state);
                let transport_c = Arc::clone(&transport);
                let creds_c = Arc::clone(&creds);
                tokio::spawn(async move {
                    let (read_half, mut write_half) = stream.into_split();
                    let reader = BufReader::new(read_half);
                    let mut lines = reader.lines();
                    while let Ok(Some(line)) = lines.next_line().await {
                        let trimmed = line.trim();
                        if trimmed.is_empty() {
                            continue;
                        }
                        if let Ok(v) = serde_json::from_str::<Value>(trimmed) {
                            match v.get("__cmd").and_then(|x| x.as_str()) {
                                Some("status") => {
                                    let mut report = {
                                        let mgr = state_c.lock().await;
                                        mgr.status_report()
                                    };
                                    if let Some(obj) = report.as_object_mut() {
                                        obj.insert("transport".to_string(), transport_c.status_json());
                                    }
                                    if let Ok(mut json_line) = serde_json::to_string(&report) {
                                        json_line.push('\n');
                                        let _ = write_half.write_all(json_line.as_bytes()).await;
                                        let _ = write_half.flush().await;
                                    }
                                    break;
                                }
                                Some("usb_pause") => {
                                    transport_c.usb.set_paused(true);
                                    info!("USB serial paused via control command");
                                    let mut resp = transport_c.status_json();
                                    if let Some(obj) = resp.as_object_mut() {
                                        obj.insert("ok".to_string(), Value::Bool(true));
                                    }
                                    if let Ok(mut json_line) = serde_json::to_string(&resp) {
                                        json_line.push('\n');
                                        let _ = write_half.write_all(json_line.as_bytes()).await;
                                        let _ = write_half.flush().await;
                                    }
                                    break;
                                }
                                Some("usb_resume") => {
                                    transport_c.usb.set_paused(false);
                                    info!("USB serial resumed via control command");
                                    let mut resp = transport_c.status_json();
                                    if let Some(obj) = resp.as_object_mut() {
                                        obj.insert("ok".to_string(), Value::Bool(true));
                                    }
                                    if let Ok(mut json_line) = serde_json::to_string(&resp) {
                                        json_line.push('\n');
                                        let _ = write_half.write_all(json_line.as_bytes()).await;
                                        let _ = write_half.flush().await;
                                    }
                                    break;
                                }
                                Some("usb_status") => {
                                    let resp = transport_c.status_json();
                                    if let Ok(mut json_line) = serde_json::to_string(&resp) {
                                        json_line.push('\n');
                                        let _ = write_half.write_all(json_line.as_bytes()).await;
                                        let _ = write_half.flush().await;
                                    }
                                    break;
                                }
                                _ => {}
                            }
                        }
                        match parse_socket_line(trimmed) {
                            Ok(parsed) => {
                                let (ls_addr, csrf) = {
                                    let mut c = creds_c.lock().await;
                                    if let (Some(a), Some(t)) = (parsed.ls_addr, parsed.csrf) {
                                        c.addr = a;
                                        c.csrf = t;
                                    }
                                    (c.addr.clone(), c.csrf.clone())
                                };

                                let (outgoing, lookup_id) = {
                                    let mut mgr = state_c.lock().await;
                                    mgr.apply_event(parsed.event)
                                };
                                for out in outgoing {
                                    if let ServerMessage::StateUpdate {
                                        ref harness,
                                        ref session_id,
                                        ref title,
                                        ref status,
                                        ref tool,
                                        ..
                                    } = out
                                    {
                                        info!(
                                            "Hook state: harness={} session={} status={:?} title='{}' tool='{}'",
                                            harness, session_id, status, title, tool
                                        );
                                    }
                                    transport_c.broadcast(&out);
                                }

                                if let Some(full_id) = lookup_id {
                                    if !ls_addr.is_empty() && !csrf.is_empty() {
                                        let state_t = Arc::clone(&state_c);
                                        let transport_t = Arc::clone(&transport_c);
                                        tokio::spawn(async move {
                                            let raw_id = full_id
                                                .strip_prefix("agy:")
                                                .unwrap_or(&full_id)
                                                .to_string();
                                            if let Some(title) =
                                                fetch_conversation_title(&ls_addr, &csrf, &raw_id)
                                                    .await
                                            {
                                                let updates = {
                                                    let mut mgr = state_t.lock().await;
                                                    mgr.set_session_title(&full_id, title.clone())
                                                };
                                                if !updates.is_empty() {
                                                    info!(
                                                        "Resolved conversation title: {} -> '{}'",
                                                        full_id, title
                                                    );
                                                }
                                                for u in updates {
                                                    transport_t.broadcast(&u);
                                                }
                                            }
                                        });
                                    }
                                }
                            }
                            Err(e) => {
                                warn!("Ignoring invalid hook JSON: {}", e);
                            }
                        }
                    }
                });
            }
            Err(e) => {
                warn!("Unix socket accept error: {}", e);
                tokio::time::sleep(Duration::from_millis(50)).await;
            }
        }
    }
}

fn main() {
    let cli = Cli::parse();
    match cli.cmd {
        Command::Hook { socket } => {
            // Fast synchronous path: avoid spinning up Tokio runtime for <3ms hook latency.
            run_hook(&socket);
        }
        Command::Status { socket, json } => {
            run_status(&socket, json);
        }
        Command::Usb { action, socket } => {
            run_usb_cmd(&action, &socket);
        }
        Command::Sim {
            state,
            workspace,
            title,
            tool,
            arg,
            session,
            model,
            socket,
        } => {
            run_sim(
                &state,
                &workspace,
                title.as_deref(),
                &tool,
                &arg,
                &session,
                &model,
                &socket,
            );
        }
        Command::Daemon {
            ws_port,
            discover_port,
            socket,
            done_hold_secs,
            usb,
        } => {
            let rt = tokio::runtime::Builder::new_multi_thread()
                .enable_all()
                .build()
                .expect("failed to start tokio runtime");
            if let Err(e) =
                rt.block_on(run_daemon(ws_port, discover_port, socket, done_hold_secs, usb))
            {
                eprintln!("Daemon error: {}", e);
                std::process::exit(1);
            }
        }
    }
}
