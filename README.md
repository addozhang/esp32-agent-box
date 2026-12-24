# esp32-agent-box (AgentBox)

**English** | [简体中文](README.zh-CN.md)

A universal Coding Agent desktop status companion built for the **ALIENTEK ATK-DNESP32S3-BOX** (default **Style D: Warm Amber Retro Dot-Matrix** clock, with a switchable **Style B: Neo-Terminal HUD**). It ships with a built-in **Antigravity** hook adapter and a zero-dependency **DeepSeek Harness (`dsh`)** native plugin, using a generic NDJSON protocol and a `Transport` abstraction for multi-harness coexistence and future USB serial dual-mode support.

## Preview

<table>
  <tr>
    <td align="center" valign="top" width="33%">
      <img src="docs/assets/style-d-idle.gif" alt="Style D: Standby Clock" width="240" />
    </td>
    <td align="center" valign="top" width="33%">
      <img src="docs/assets/style-d-active.gif" alt="Style D: Multi-State and Harness Badges" width="240" />
    </td>
    <td align="center" valign="top" width="33%">
      <img src="docs/assets/style-b-hud.gif" alt="Style B: Neo-Terminal HUD" width="240" />
    </td>
  </tr>
  <tr>
    <td align="center" valign="top" width="33%">
      <sub><b>Style D · Standby Clock</b><br />Amber LED dot-matrix clock &amp; breathing bar</sub>
    </td>
    <td align="center" valign="top" width="33%">
      <sub><b>Style D · Multi-State &amp; Harness</b><br />4-state matrix &amp; solid color harness pills</sub>
    </td>
    <td align="center" valign="top" width="33%">
      <sub><b>Style B · Neo-Terminal HUD</b><br />Hold K1 or tap top bar to switch anytime</sub>
    </td>
  </tr>
</table>

## Architecture

### Architecture Diagram

```mermaid
flowchart TD
    AGENT["Coding Agent Harness (Antigravity Hook / DeepSeek Harness dsh)"]
    HOOK["agent-box-bridge hook (Rust, < 5ms) / dsh-agent-box plugin"]
    UDS["Unix Domain Socket (/tmp/agent-box-bridge.sock)"]

    subgraph DAEMON["com.agent-box.bridge (macOS launchd daemon)"]
        STATE["Multi-session State Machine (steady focus / preemption / subtask keep-alive)"]
        TITLE["Title Resolver (event title / GetConversation API)"]
        BITMAP["1-bit CJK Bitmap Renderer (STHeiti Medium.ttc)"]
        TRANSPORT["Transport Abstraction (NDJSON protocol)"]
        STATE --> TITLE --> BITMAP --> TRANSPORT
        STATE --> TRANSPORT
    end

    subgraph ESP["ATK-DNESP32S3-BOX (ESP-IDF v5.5.x)"]
        NET["Wi-Fi STA / SoftAP + WebSocket Client"]
        LCD["ST7789 240x320 Portrait (Style D / Style B)"]
        AUDIO["NS4168 24kHz I2S Chimes"]
        IMU["QMI8658A 180° Auto-Rotate + Buttons / Touch"]
        NET --> LCD
        NET --> AUDIO
        IMU --> LCD
    end

    AGENT -->|"stdin JSON"| HOOK
    HOOK --> UDS --> STATE
    TRANSPORT -->|"UDP :8788 discovery + WebSocket :8787"| NET
    TRANSPORT -.->|"USB serial dual-mode reserved"| NET
```

### Components

- **Harness Adapters**:
  - **Antigravity** (`agent-box-bridge hook`): Synchronously reads lifecycle JSON from `~/.gemini/config/hooks.json`, forwards it to the Unix socket, and returns `{}` immediately (< 5ms).
  - **DeepSeek Harness (`dsh`)** (`harnesses/dsh/`): Zero-dependency native Cordis plugin that listens to `session/event` and `agent/status` and streams `thinking` / `tool_start` / `tool_error` / `title_update` / `done` / `error` / `canceled` (including native user cancellation and live title updates).
- **Rust Bridge Daemon (`com.agent-box.bridge`)**:
  - Manages the multi-session state machine (steady focus without screen stealing, `DONE!` / `ERR!` high-priority preemption, yielding after `Done`, 3-minute `Idle` eviction, and `fullyIdle: false` subtask keep-alive).
  - **Zero local DB reads**: Title resolution prefers explicit event titles (such as `dsh`'s `session/title` or a direct `title` field), calls the `GetConversation` API for Antigravity when LS credentials are provided, and otherwise falls back to the workspace name.
  - Isolates all sessions with `<harness>:<id>` namespaced IDs (e.g., `agy:<uuid>`, `dsh:<session>`) and carries an explicit `harness` field across the wire protocol and `agent-box-bridge status`.
  - Streams NDJSON through a unified `Transport` abstraction: currently UDP `:8788` auto-discovery (global + directed subnet broadcast) and WebSocket `:8787`, with USB serial reserved for dual-mode expansion.
- **ESP32-S3 Firmware (`firmware/`)**:
  - ST7789 240×320 portrait display: retro dot-matrix clock when idle, animated LED status matrix, independent marquee title, `7×12` Menlo tool line, and high-contrast solid colored harness pill badges (`AGY` / `DSH` / `CLD` / `CDX`) in the footer.
  - NS4168 24kHz I²S: soft-clipped synthesized chimes (ascending triad for `Done`, descending dual-tone for `Error`).
  - QMI8658A 6-axis IMU & input: 180° auto-rotation (display and touch coordinates flip in sync), plus `K0 / K1 / K2` hardware buttons and touchscreen dismissal.

## Multi-Session & Subtask Scheduling

- **Top-bar identity**: Shows the active session's workspace/repository name in the top-right corner (`AGENT BOX` in standby or AP mode), with the real short session title directly above the tool line.
- **Steady focus**: While viewing an active session, background `Thinking` / `Tool` events only update the top-bar status dots and active count without interrupting the screen.
- **Preemption & auto-yield**:
  - Any background session entering `DONE!` / `ERR!` immediately preempts the display and plays its chime.
  - While showing `Done`, a **newly started session** takes focus immediately; an already-running background session takes over after a 5-second grace period.
  - When the active session becomes `Idle` (canceled, 30s done timeout, or tapped away), focus automatically hands off to the highest-priority active session (`Error` > `Done` > most recently active).
- **Auto-eviction & skipping**: `Idle` sessions with no new events for 3 minutes are automatically removed. Pressing `K1` skips `Idle` sessions whenever any non-idle session exists (cycles all sessions only when everything is idle).
- **Background subtask keep-alive**: A `Stop` hook with `fullyIdle: false` keeps the session active showing `subtask running...` instead of firing a premature `DONE!` alert until `fullyIdle: true` arrives.

## Hardware Controls

| Button / Gesture | Action |
| :--- | :--- |
| **`K0 (BOOT)` short press** | Replay the current status chime |
| **`K0 (BOOT)` long press ≥ 1.2s** | Flip 180° rotation polarity and persist to NVS (`rot_inv`) |
| **`K1` short press** | Switch active session (automatically skips `Idle` when active sessions exist) |
| **`K1` long press ≥ 0.8s** / **tap top bar** | Toggle theme: **Style D (Retro Dot-Matrix, default)** / Style B (Neo-Terminal HUD), persisted to NVS (`ui_thm`) |
| **`K2` short press** | Toggle mute (persisted to NVS) |
| **`K2` long press ≥ 3s** | Enter SoftAP provisioning (`AgentBox-Setup`, default password `12345678`, portal `http://192.168.4.1`, with Captive Portal auto-popup) |
| **Touch screen** | Dismiss `DONE!` / `ERR!`; hands off to the next active session if one exists, otherwise returns to the standby clock |
| **Flip unit 180°** | IMU detects orientation change and rotates the UI (400ms hysteresis debounce) |

> **Auto-fallback provisioning**: If the board fails to connect to saved Wi-Fi for 20 seconds after boot, it automatically falls back to `AgentBox-Setup` SoftAP mode without erasing existing Wi-Fi credentials (credentials are only overwritten after submitting a new config; tap `CANCEL & REBOOT` or power-cycle to restore the previous network).

## Hardware Baseline (ATK-DNESP32S3-BOX)

| Module | Spec |
| :--- | :--- |
| **SoC** | ESP32-S3 (16MB Flash / 8MB Octal PSRAM) |
| **Display** | ST7789 240×320 (8-bit 8080 parallel) |
| **Touch** | CHSC5432 capacitive touch (I²C `0x2E`) |
| **Audio** | NS4168 direct I²S (24kHz mono) |
| **IO Expander** | XL9555 (I²C `0x20`, buttons / backlight / amp enable) |
| **IMU** | QMI8658A 6-axis (I²C `0x6A`, portrait vertical axis is `ay`) |

## Quick Start

### 1. Build and Install the Rust Bridge

```bash
cd bridge
cargo test && cargo build --release
ln -sf "$(pwd)/target/release/agent-box-bridge" ~/.local/bin/agent-box-bridge
```

### 2. Configure `launchd` Auto-Start (macOS)

```bash
# Copy the template and replace <YOUR_USER> with your macOS username
cp launchd/com.agent-box.bridge.plist.example ~/Library/LaunchAgents/com.agent-box.bridge.plist
launchctl bootstrap gui/$(id -u) ~/Library/LaunchAgents/com.agent-box.bridge.plist
```

Common service commands:

```bash
# Check status
launchctl print gui/$(id -u)/com.agent-box.bridge | grep -E "state =|pid =|last exit"

# Follow live logs
tail -f /tmp/agent-box-bridge.log /tmp/agent-box-bridge.err.log

# Restart service (after rebuilding the Rust bridge)
launchctl kickstart -k gui/$(id -u)/com.agent-box.bridge

# Stop / unload
launchctl bootout gui/$(id -u) ~/Library/LaunchAgents/com.agent-box.bridge.plist
```

### 3. Connect a Harness

#### Antigravity

Merge the `"agent-box"` block from [hooks/hooks.example.json](hooks/hooks.example.json) into `~/.gemini/config/hooks.json`.

#### DeepSeek Harness (`dsh`)

Install the zero-dependency native plugin [harnesses/dsh/](harnesses/dsh/README.md) into your `dsh` profile (e.g., `web` / `desktop`):

```bash
dsh plugin --profile web add "$(pwd)/harnesses/dsh"
```

After installation, ensure `"dsh-agent-box"` is listed in `dsh.profile.bundles` in that profile's `package.json` (see [harnesses/dsh/README.md](harnesses/dsh/README.md)).

Other harnesses can stream generic NDJSON lines containing a `"harness"` field directly to `/tmp/agent-box-bridge.sock` (see `bridge/src/hook_generic.rs`).

### 4. Build and Flash the ESP32-S3 Firmware

> Note: When updating firmware, **do NOT run `erase-flash`** so that saved Wi-Fi credentials, mute state, theme, and rotation polarity in NVS are preserved.

```bash
source ~/esp/v5.5.x/esp-idf/export.sh
cd firmware
idf.py build
idf.py -p /dev/cu.usbmodemXXXX -b 460800 flash
```

### 5. Status & Simulation

```bash
# Inspect active / total sessions (add --json for raw JSON output)
agent-box-bridge status

agent-box-bridge sim thinking --workspace demo-app --title "Demo Session"
agent-box-bridge sim tool --workspace demo-app --title "CJK Dot-Matrix Title & Marquee Test" --tool run_command --arg "cargo test --lib"
agent-box-bridge sim done --workspace demo-app
agent-box-bridge sim error --workspace demo-app
```

## Directory Structure

- `bridge/`: Single Rust binary (`hook` / `daemon` / `status` / `sim`) with the `Transport` abstraction, Antigravity adapter (`hook_agy.rs` / `agy_api.rs`), generic harness protocol (`hook_generic.rs`), multi-session state machine, and system-font bitmap rendering.
- `harnesses/dsh/`: Zero-dependency native Cordis plugin for DeepSeek Harness (`dsh-agent-box`).
- `firmware/`: Self-contained ESP-IDF v5.5.x project (LCD / Touch / Audio / IMU / XL9555 BSP, SoftAP provisioning portal, and Style D / Style B renderers).
- `hooks/hooks.example.json`: Global hook configuration template (`~/.gemini/config/hooks.json`).
- `launchd/com.agent-box.bridge.plist.example`: macOS `launchd` auto-start plist template.
- `docs/assets/`: Demo GIFs for the README (Style D standby / multi-state & harness badges / Style B terminal HUD).
