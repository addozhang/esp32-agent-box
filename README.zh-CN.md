# esp32-agent-box (AgentBox)

[English](README.md) | **简体中文**

基于正点原子 **ATK-DNESP32S3-BOX**（风格 D：暖琥珀复古点阵时钟牌，内置可切换的风格 B 极客终端 HUD）的通用 Coding Agent 桌面实时状态伴侣。内置 **Antigravity** Hook 适配器与 **DeepSeek Harness (`dsh`)** 原生插件，通过通用 NDJSON 协议与 `Transport` 抽象支持多 Harness 共存及 USB 串口双模扩展。

## 效果预览

<table>
  <tr>
    <td align="center" valign="top" width="33%">
      <img src="docs/assets/style-d-idle.gif" alt="风格 D：待机时钟" width="240" />
    </td>
    <td align="center" valign="top" width="33%">
      <img src="docs/assets/style-d-active.gif" alt="风格 D：工作流与多 Harness 标签" width="240" />
    </td>
    <td align="center" valign="top" width="33%">
      <img src="docs/assets/style-b-hud.gif" alt="风格 B：极客终端 HUD" width="240" />
    </td>
  </tr>
  <tr>
    <td align="center" valign="top" width="33%">
      <sub><b>风格 D · 待机时钟</b><br />琥珀 LED 点阵时钟与呼吸灯带</sub>
    </td>
    <td align="center" valign="top" width="33%">
      <sub><b>风格 D · 工作流与多 Harness</b><br />四态灯阵与实心彩色徽章</sub>
    </td>
    <td align="center" valign="top" width="33%">
      <sub><b>风格 B · 极客终端 HUD</b><br />长按 K1 或点顶栏随时切换</sub>
    </td>
  </tr>
</table>

## 架构概览

### 架构图

```mermaid
flowchart TD
    AGENT["Coding Agent Harness (Antigravity Hook / DeepSeek Harness dsh)"]
    HOOK["agent-box-bridge hook (Rust, < 5ms) / dsh-agent-box 插件"]
    UDS["Unix Domain Socket (/tmp/agent-box-bridge.sock)"]

    subgraph DAEMON["com.agent-box.bridge (macOS launchd 常驻守护进程)"]
        STATE["多会话状态机 (稳态不抢屏 / 抢占 / 子任务保活)"]
        TITLE["标题解析 (事件直传 / GetConversation API)"]
        BITMAP["1-bit 中文点阵渲染 (STHeiti Medium.ttc)"]
        TRANSPORT["Transport 抽象 (NDJSON 协议)"]
        STATE --> TITLE --> BITMAP --> TRANSPORT
        STATE --> TRANSPORT
    end

    subgraph ESP["ATK-DNESP32S3-BOX (ESP-IDF v5.5.x)"]
        NET["Wi-Fi STA / SoftAP + WebSocket 客户端"]
        LCD["ST7789 240x320 竖屏 (风格 D / 风格 B)"]
        AUDIO["NS4168 24kHz I2S 提示音"]
        IMU["QMI8658A 180° 自动旋转 + 按键/触摸"]
        NET --> LCD
        NET --> AUDIO
        IMU --> LCD
    end

    AGENT -->|"stdin JSON"| HOOK
    HOOK --> UDS --> STATE
    TRANSPORT -->|"UDP :8788 自动发现 + WebSocket :8787"| NET
    TRANSPORT -.->|"预留 USB 串口双模"| NET
```

### 模块说明

- **Harness 接入层**：
  - **Antigravity**（`agent-box-bridge hook`）：同步读取 `~/.gemini/config/hooks.json` 传入的生命周期 JSON，转发至 Unix Socket 后立即返回 `{}`（< 5ms）。
  - **DeepSeek Harness (`dsh`)**（`harnesses/dsh/`）：零依赖原生 Cordis 插件，监听 `session/event` 与 `agent/status`，直接推送 `thinking` / `tool_start` / `tool_error` / `title_update` / `done` / `error` / `canceled`（含原生用户取消与实时标题更新）。
- **Rust Bridge 守护进程（`com.agent-box.bridge`）**：
  - 维护多会话状态机（稳态不抢屏、`DONE!` / `ERR!` 高优抢占、`Done` 后新会话让位、`Idle` 3 分钟清理、`fullyIdle: false` 子任务保活）。
  - 标题解析完全不读取任何本地数据库：优先使用 Harness 事件直传标题（如 `dsh` 的 `session/title` 或显式 `title` 字段），Antigravity 在提供 LS 凭证时调用 `GetConversation` API，否则回退显示仓库名。
  - 所有会话统一使用 `<harness>:<id>` 命名空间隔离（如 `agy:<uuid>`、`dsh:<session>`），并在协议与 `agent-box-bridge status` 中显式携带 `harness` 字段。
  - 通过统一的 `Transport` 抽象输出 NDJSON 协议：当前使用 UDP `:8788` 自动发现（全局 + 子网定向广播）与 WebSocket `:8787`，并预留 USB 串口扩展。
- **ESP32-S3 固件层（`firmware/`）**：
  - ST7789 240×320 竖屏：待机显示复古点阵时钟，工作态显示状态灯阵、独立跑马灯与 `7×12` Menlo 工具行，并在底栏展示高对比度实心彩色 Harness 徽章（`AGY` / `DSH` / `CLD` / `CDX`）。
  - NS4168 24kHz I²S：软限幅合成提示音（`Done` 上行三和弦 / `Error` 下行双音）。
  - QMI8658A 6 轴 IMU 与交互：180° 自动旋转（画面与触摸坐标同步翻转），支持 `K0 / K1 / K2` 物理按键与触摸消警。

## 多会话与子任务调度策略

- **顶栏辨识**：工作态右上角显示当前会话所属仓库名（待机或 AP 模式显示 `AGENT BOX`）；工具行上方显示侧边栏真实短标题。
- **稳态不抢屏**：当前聚焦活跃会话时，后台其他会话的 `Thinking` / `Tool` 事件只更新顶栏状态圆点与活跃计数，不打断当前画面。
- **高优抢占与自动让位**：
  - 任意后台会话触发 `DONE!` / `ERR!` 时立刻抢占切屏并响提示音；
  - 当前展示 `Done` 时，**新启动的会话**立即自动切过去；后台已在运行的会话在 5 秒保护期后自动让位；
  - 会话进入 `Idle`（取消、30 秒完成超时或点屏消掉）时，自动接力切到后台优先级最高的活跃会话（`Error` > `Done` > 最近活跃）。
- **自动清理与跳转**：`Idle` 会话连续 3 分钟无新事件自动从列表移除；`K1` 切换时自动跳过 `Idle` 会话（全部空闲时才正常轮询）。
- **后台子任务保活**：`Stop` hook 携带 `fullyIdle: false` 时保持在活跃态并显示 `subtask running...`，不提前报 `DONE!`，直到真正 `fullyIdle: true`。

## 硬件操作

| 按键 / 交互 | 功能 |
| :--- | :--- |
| **`K0 (BOOT)` 短按** | 重播当前状态提示音 |
| **`K0 (BOOT)` 长按 ≥ 1.2s** | 翻转 180° 旋转极性并持久化到 NVS（`rot_inv`） |
| **`K1` 短按** | 切换活跃会话（存在活跃会话时自动跳过 `Idle`） |
| **`K1` 长按 ≥ 0.8s** / **点顶部栏** | 切换主题：**风格 D（复古点阵，默认）** / 风格 B（极客终端），写入 NVS（`ui_thm`） |
| **`K2` 短按** | 静音 / 取消静音（持久化到 NVS） |
| **`K2` 长按 ≥ 3s** | 进入 SoftAP 配网模式（热点 `AgentBox-Setup`，默认密码 `12345678`，配网地址 `http://192.168.4.1`，支持 Captive Portal 自动弹窗） |
| **触摸屏幕** | 消掉 `DONE!` / `ERR!`；后台若有活跃会话则自动接力切换，否则返回待机时钟 |
| **倒置盒子 180°** | IMU 自动检测并旋转 UI（400ms 防抖迟滞） |

> **自动回退配网**：开机若连续 20 秒无法连上已保存的 Wi-Fi，盒子会自动切入 `AgentBox-Setup` SoftAP 配网模式，且不会抹除原有 Wi-Fi 凭证（仅在提交新配置后覆盖；点页面中的 `CANCEL & REBOOT` 或直接断电重启即可恢复原配置）。

## 硬件规格基线（ATK-DNESP32S3-BOX）

| 模块 | 规格 |
| :--- | :--- |
| **主控 SoC** | ESP32-S3（16MB Flash / 8MB Octal PSRAM） |
| **显示屏** | ST7789 240×320（8-bit 8080 并口） |
| **触摸屏** | CHSC5432 电容触摸（I²C `0x2E`） |
| **音频** | NS4168 直连 I²S（24kHz 单声道） |
| **IO 扩展** | XL9555（I²C `0x20`，按键 / 背光 / 功放控制） |
| **IMU** | QMI8658A 6 轴（I²C `0x6A`，竖屏垂直轴为 `ay`） |

## 快速开始

### 1. 构建并安装 Rust Bridge

```bash
cd bridge
cargo test && cargo build --release
ln -sf "$(pwd)/target/release/agent-box-bridge" ~/.local/bin/agent-box-bridge
```

### 2. 配置 `launchd` 开机自启（macOS）

```bash
# 复制模板并把 <YOUR_USER> 替换为你的 macOS 用户名
cp launchd/com.agent-box.bridge.plist.example ~/Library/LaunchAgents/com.agent-box.bridge.plist
launchctl bootstrap gui/$(id -u) ~/Library/LaunchAgents/com.agent-box.bridge.plist
```

常用运维命令：

```bash
# 查看运行状态
launchctl print gui/$(id -u)/com.agent-box.bridge | grep -E "state =|pid =|last exit"

# 查看实时日志
tail -f /tmp/agent-box-bridge.log /tmp/agent-box-bridge.err.log

# 重启服务（重新编译 Rust bridge 后执行）
launchctl kickstart -k gui/$(id -u)/com.agent-box.bridge

# 停止 / 卸载
launchctl bootout gui/$(id -u) ~/Library/LaunchAgents/com.agent-box.bridge.plist
```

### 3. 接入 Harness

#### Antigravity

将 [hooks/hooks.example.json](hooks/hooks.example.json) 中的 `"agent-box"` 节点合并到 `~/.gemini/config/hooks.json`。

#### DeepSeek Harness (`dsh`)

安装零依赖原生插件 [harnesses/dsh/](harnesses/dsh/README.md) 到你的 `dsh` profile（如 `web` / `desktop`）：

```bash
dsh plugin --profile web add "$(pwd)/harnesses/dsh"
```

安装后在对应 profile 的 `package.json` → `dsh.profile.bundles` 中确保包含 `"dsh-agent-box"`（详见 [harnesses/dsh/README.md](harnesses/dsh/README.md)）。

其他 Harness 也可以直接向 `/tmp/agent-box-bridge.sock` 发送带 `"harness"` 字段的通用 NDJSON 行（见 `bridge/src/hook_generic.rs`）。

### 4. 构建与烧录 ESP32-S3 固件

> 注意：更新固件时**不要执行 `erase-flash`**，以保留 NVS 中已保存的 Wi-Fi 凭证、静音、主题与旋转极性设置。

```bash
source ~/esp/v5.5.x/esp-idf/export.sh
cd firmware
idf.py build
idf.py -p /dev/cu.usbmodemXXXX -b 460800 flash
```

### 5. 查看状态与模拟测试

```bash
# 查看当前 Active / Total 会话列表（加 --json 输出原始 JSON）
agent-box-bridge status

agent-box-bridge sim thinking --workspace demo-app --title "Demo Session"
agent-box-bridge sim tool --workspace demo-app --title "中文点阵标题与滚动测试" --tool run_command --arg "cargo test --lib"
agent-box-bridge sim done --workspace demo-app
agent-box-bridge sim error --workspace demo-app
```

## 目录结构

- `bridge/`：Rust 单二进制（`hook` / `daemon` / `status` / `sim`），含 `Transport` 抽象、Antigravity 适配器（`hook_agy.rs` / `agy_api.rs`）、通用 Harness 协议（`hook_generic.rs`）、多会话状态机与系统字体点阵渲染。
- `harnesses/dsh/`：DeepSeek Harness (`dsh`) 零依赖原生 Cordis 插件（`dsh-agent-box`）。
- `firmware/`：完全自包含的 ESP-IDF v5.5.x 工程（含 LCD / Touch / Audio / IMU / XL9555 BSP、SoftAP 配网门户与风格 D / B 渲染）。
- `hooks/hooks.example.json`：全局 Hook 配置模板（`~/.gemini/config/hooks.json`）。
- `launchd/com.agent-box.bridge.plist.example`：macOS `launchd` 开机自启配置模板。
- `docs/assets/`：README 演示动图（风格 D 待机 / 工作流与多 Harness 标签 / 风格 B 终端 HUD）。
