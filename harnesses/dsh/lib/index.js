import net from 'node:net'
import path from 'node:path'

export const name = 'agent-box'

const DEFAULT_SOCKET_PATH = '/tmp/agent-box-bridge.sock'

function sendOverUnixSocket(socketPath, payload) {
  let line
  try {
    line = `${JSON.stringify(payload)}\n`
  } catch {
    return
  }

  try {
    const socket = net.createConnection(socketPath)
    socket.setTimeout(150)
    socket.on('error', () => {
      socket.destroy()
    })
    socket.on('timeout', () => {
      socket.destroy()
    })
    socket.on('connect', () => {
      try {
        socket.write(line)
      } catch {
        // ignore write errors when bridge is restarting
      }
      socket.end()
    })
  } catch {
    // never let hardware companion telemetry interrupt dsh
  }
}

function truncateText(value, maxChars) {
  const cleaned = String(value ?? '').replace(/\s+/gu, ' ').trim()
  if (cleaned.length <= maxChars) return cleaned
  return `${cleaned.slice(0, maxChars)}...`
}

function extractToolArg(rawArgs) {
  if (!rawArgs || typeof rawArgs !== 'string') return ''
  let parsed
  try {
    parsed = JSON.parse(rawArgs)
  } catch {
    return ''
  }
  if (!parsed || typeof parsed !== 'object') return ''

  for (const key of ['command', 'CommandLine', 'cmd']) {
    if (typeof parsed[key] === 'string' && parsed[key].trim()) {
      return truncateText(parsed[key], 42)
    }
  }
  for (const key of ['path', 'file_path', 'Path', 'AbsolutePath', 'TargetFile']) {
    if (typeof parsed[key] === 'string' && parsed[key].trim()) {
      return truncateText(path.basename(parsed[key]), 42)
    }
  }
  for (const key of ['query', 'url', 'pattern', 'name', 'description']) {
    if (typeof parsed[key] === 'string' && parsed[key].trim()) {
      return truncateText(parsed[key], 42)
    }
  }
  return ''
}

function getWorkspace(meta, session) {
  const cwd = meta.cwd || session?.header?.cwd || process.cwd()
  if (typeof cwd === 'string' && cwd.trim()) {
    const base = path.basename(cwd.trim())
    if (base && base !== path.sep) return truncateText(base, 28)
  }
  return 'dsh'
}

function getTitle(ctx, meta, session) {
  if (meta.title) return meta.title
  try {
    const folded = ctx.get?.('sessionTitle')?.get?.(session)
    if (folded && typeof folded.title === 'string' && folded.title.trim()) {
      meta.title = folded.title.trim()
      return meta.title
    }
  } catch {
    // sessionTitle service is optional
  }
  return ''
}

/**
 * Attach AgentBox listeners to a Cordis context.
 * @param {object} ctx
 * @param {{ socketPath?: string, includeSubagents?: boolean }} [config]
 * @param {{ send?: (payload: object) => void }} [deps]
 */
export function attachAgentBox(ctx, config = {}, deps = {}) {
  const socketPath = config.socketPath || process.env.AGENT_BOX_SOCKET || DEFAULT_SOCKET_PATH
  const includeSubagents = Boolean(config.includeSubagents)
  const send = deps.send ?? (payload => sendOverUnixSocket(socketPath, payload))

  /** @type {Map<string, { cwd: string, title: string, model: string, active: boolean, endedTurn: boolean, lastTool: string }>} */
  const sessions = new Map()

  function shouldTrack(session) {
    if (!session || typeof session.id !== 'string' || !session.id) return false
    if (!includeSubagents && session.header?.origin === 'subagent') return false
    return true
  }

  function ensureMeta(session) {
    let meta = sessions.get(session.id)
    if (!meta) {
      meta = {
        cwd: typeof session.header?.cwd === 'string' ? session.header.cwd : '',
        title: '',
        model: '',
        active: false,
        endedTurn: false,
        lastTool: '',
      }
      sessions.set(session.id, meta)
    }
    return meta
  }

  function emit(session, meta, event, extra = {}) {
    const payload = {
      harness: 'dsh',
      event,
      session_id: session.id,
      workspace: getWorkspace(meta, session),
      ...extra,
    }
    const title = getTitle(ctx, meta, session)
    if (title) payload.title = title
    if (meta.model) payload.model = meta.model
    send(payload)
  }

  ctx.on('session/event', (session, event) => {
    if (!shouldTrack(session) || !event || typeof event.type !== 'string') return
    const meta = ensureMeta(session)
    const data = event.data ?? {}

    switch (event.type) {
      case 'workspace-root/change': {
        if (typeof data.cwd === 'string' && data.cwd.trim()) {
          meta.cwd = data.cwd.trim()
        }
        break
      }
      case 'request/context': {
        if (typeof data.model === 'string' && data.model.trim()) {
          meta.model = truncateText(data.model, 24)
        }
        break
      }
      case 'session/title': {
        if (typeof data.title === 'string' && data.title.trim()) {
          meta.title = truncateText(data.title, 64)
          send({
            harness: 'dsh',
            event: 'title_update',
            session_id: session.id,
            title: meta.title,
          })
        }
        break
      }
      case 'turn/start': {
        meta.active = true
        meta.endedTurn = false
        emit(session, meta, 'thinking', { invocation_num: 0 })
        break
      }
      case 'step/start': {
        meta.active = true
        meta.endedTurn = false
        const step = Number.isFinite(data.step) ? data.step : 0
        emit(session, meta, 'thinking', { invocation_num: step })
        break
      }
      case 'tool/call': {
        meta.active = true
        meta.endedTurn = false
        const toolName = typeof data.name === 'string' && data.name.trim() ? data.name.trim() : 'tool'
        meta.lastTool = toolName
        emit(session, meta, 'tool_start', {
          tool: truncateText(toolName, 24),
          arg: extractToolArg(data.arguments),
        })
        break
      }
      case 'tool/result': {
        const isErr = Boolean(data.message?.isError || data.error)
        if (isErr) {
          const toolName =
            (typeof data.message?.toolName === 'string' && data.message.toolName.trim()) ||
            meta.lastTool ||
            'tool'
          const reason =
            data.error?.reason || data.error?.message || data.error?.code || 'tool error'
          emit(session, meta, 'tool_error', {
            tool: truncateText(toolName, 24),
            error: truncateText(reason, 48),
          })
        }
        break
      }
      case 'turn/end': {
        meta.active = false
        meta.endedTurn = true
        const kind = data.reason?.kind
        if (kind === 'completed' || kind === 'max-tokens') {
          emit(session, meta, 'done', { summary: kind })
        } else if (kind === 'error') {
          const msg = data.reason?.error?.message || data.reason?.error?.code || 'ERROR'
          emit(session, meta, 'error', { error: truncateText(msg, 48) })
        } else if (kind === 'blocked') {
          emit(session, meta, 'error', { summary: 'BLOCKED' })
        } else if (kind === 'aborted' || kind === 'interrupted' || kind === 'forked') {
          emit(session, meta, 'canceled')
        } else {
          emit(session, meta, 'done', { summary: 'completed' })
        }
        break
      }
      default:
        break
    }
  })

  ctx.on('agent/status', ({ agent, status }) => {
    const session = agent?.session
    if (!shouldTrack(session)) return
    const meta = ensureMeta(session)
    if (status === 'running') {
      if (!meta.active) {
        meta.active = true
        meta.endedTurn = false
        emit(session, meta, 'thinking', { invocation_num: 0 })
      }
    } else if (status === 'idle') {
      if (meta.active && !meta.endedTurn) {
        meta.active = false
        emit(session, meta, 'canceled')
      }
    }
  })

  ctx.on('session/disposed', session => {
    if (session?.id) sessions.delete(session.id)
  })
}

export function apply(ctx, config = {}) {
  attachAgentBox(ctx, config)
}
