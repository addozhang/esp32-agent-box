# dsh-agent-box

零依赖的 **DeepSeek Harness (`dsh`)** 原生 Cordis 插件，将 `dsh` 的会话生命周期（`turn/start`、`step/start`、`session/title`、`tool/call`、`tool/result`、`turn/end` 以及 `agent/status` 用户取消）实时推送到 `agent-box-bridge` Unix Domain Socket。

## 安装到 `dsh` profile

```bash
# 以 web profile 为例（desktop profile 同理）
dsh plugin --profile web add /path/to/esp32-agent-box/harnesses/dsh
```

安装后确认 `~/.dsh/profiles/web/package.json` 的 `dsh.profile.bundles` 中包含 `"dsh-agent-box"`：

```json
{
  "dsh": {
    "profile": {
      "bundles": [
        "@deepseek-ai/dsh-base",
        "@deepseek-ai/dsh-web-app",
        "dsh-agent-box"
      ]
    }
  }
}
```

## 可选配置

在 profile 的 `cordis.patch.yml` 中按需覆盖：

```yaml
- id: agent-box
  config:
    socketPath: /tmp/agent-box-bridge.sock   # 默认，也可通过环境变量 AGENT_BOX_SOCKET 指定
    includeSubagents: false                  # 默认忽略 origin=subagent 的子会话
```

## 运行测试

```bash
npm test
```
