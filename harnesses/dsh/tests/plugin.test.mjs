import assert from 'node:assert/strict'
import { EventEmitter } from 'node:events'
import fs from 'node:fs'
import net from 'node:net'
import os from 'node:os'
import path from 'node:path'
import test from 'node:test'

import { attachAgentBox } from '../lib/index.js'

function createMockCtx() {
  const bus = new EventEmitter()
  return {
    on(event, listener) {
      bus.on(event, listener)
      return () => bus.off(event, listener)
    },
    emit(event, ...args) {
      bus.emit(event, ...args)
    },
    get() {
      return undefined
    },
  }
}

test('maps full dsh lifecycle events including title_update and tool errors', () => {
  const ctx = createMockCtx()
  const events = []
  attachAgentBox(ctx, {}, { send: p => events.push(p) })

  const session = { id: 'sess-abc123', header: { cwd: '/workspace/demo-api' } }

  ctx.emit('session/event', session, { type: 'turn/start', data: { turn: 1 } })
  ctx.emit('session/event', session, { type: 'session/title', data: { title: 'Refactor Auth Flow' } })
  ctx.emit('session/event', session, { type: 'request/context', data: { model: 'deepseek-chat' } })
  ctx.emit('session/event', session, {
    type: 'tool/call',
    data: { name: 'bash', arguments: JSON.stringify({ command: 'npm test' }) },
  })
  ctx.emit('session/event', session, {
    type: 'tool/result',
    data: { message: { isError: true, toolName: 'bash' }, error: { code: 'EXIT_1', reason: 'exit 1' } },
  })
  ctx.emit('session/event', session, {
    type: 'turn/end',
    data: { turn: 1, reason: { kind: 'completed' } },
  })

  assert.equal(events.length, 5)
  assert.deepEqual(events[0], {
    harness: 'dsh',
    event: 'thinking',
    session_id: 'sess-abc123',
    workspace: 'demo-api',
    invocation_num: 0,
  })
  assert.deepEqual(events[1], {
    harness: 'dsh',
    event: 'title_update',
    session_id: 'sess-abc123',
    title: 'Refactor Auth Flow',
  })
  assert.deepEqual(events[2], {
    harness: 'dsh',
    event: 'tool_start',
    session_id: 'sess-abc123',
    workspace: 'demo-api',
    title: 'Refactor Auth Flow',
    model: 'deepseek-chat',
    tool: 'bash',
    arg: 'npm test',
  })
  assert.deepEqual(events[3], {
    harness: 'dsh',
    event: 'tool_error',
    session_id: 'sess-abc123',
    workspace: 'demo-api',
    title: 'Refactor Auth Flow',
    model: 'deepseek-chat',
    tool: 'bash',
    error: 'exit 1',
  })
  assert.deepEqual(events[4], {
    harness: 'dsh',
    event: 'done',
    session_id: 'sess-abc123',
    workspace: 'demo-api',
    title: 'Refactor Auth Flow',
    model: 'deepseek-chat',
    summary: 'completed',
  })
})

test('handles user abort and early pre-step idle cancellation', () => {
  const ctx = createMockCtx()
  const events = []
  attachAgentBox(ctx, {}, { send: p => events.push(p) })

  const session = { id: 'sess-cancel', header: { cwd: '/workspace/app' } }
  const agent = { session }

  ctx.emit('agent/status', { agent, status: 'running' })
  ctx.emit('agent/status', { agent, status: 'idle' })
  ctx.emit('session/event', session, { type: 'turn/start', data: { turn: 2 } })
  ctx.emit('session/event', session, {
    type: 'turn/end',
    data: { turn: 2, reason: { kind: 'aborted', reason: { kind: 'user' } } },
  })
  ctx.emit('agent/status', { agent, status: 'idle' })

  assert.deepEqual(
    events.map(e => e.event),
    ['thinking', 'canceled', 'thinking', 'canceled'],
  )
})

test('filters subagent sessions unless includeSubagents is true', () => {
  const ctxDefault = createMockCtx()
  const defaultEvents = []
  attachAgentBox(ctxDefault, {}, { send: p => defaultEvents.push(p) })

  const sub = { id: 'sub-1', header: { cwd: '/workspace/app', origin: 'subagent' } }
  ctxDefault.emit('session/event', sub, { type: 'turn/start', data: { turn: 1 } })
  assert.equal(defaultEvents.length, 0)

  const ctxInclude = createMockCtx()
  const includedEvents = []
  attachAgentBox(ctxInclude, { includeSubagents: true }, { send: p => includedEvents.push(p) })
  ctxInclude.emit('session/event', sub, { type: 'turn/start', data: { turn: 1 } })
  assert.equal(includedEvents.length, 1)
  assert.equal(includedEvents[0].event, 'thinking')
})

test('streams NDJSON lines over a real Unix domain socket', async () => {
  const sockPath = path.join(os.tmpdir(), `dsh-agent-box-test-${process.pid}.sock`)
  try {
    fs.unlinkSync(sockPath)
  } catch {
    // ignore
  }

  const received = []
  const server = net.createServer(conn => {
    let buf = ''
    conn.on('data', chunk => {
      buf += chunk.toString('utf8')
    })
    conn.on('end', () => {
      for (const line of buf.split('\n')) {
        if (line.trim()) received.push(JSON.parse(line))
      }
    })
  })

  await new Promise(resolve => server.listen(sockPath, resolve))
  try {
    const ctx = createMockCtx()
    attachAgentBox(ctx, { socketPath: sockPath })
    const session = { id: 'sock-1', header: { cwd: '/workspace/sock-demo' } }
    ctx.emit('session/event', session, { type: 'turn/start', data: { turn: 1 } })
    await new Promise(resolve => setTimeout(resolve, 60))

    assert.equal(received.length, 1)
    assert.equal(received[0].harness, 'dsh')
    assert.equal(received[0].event, 'thinking')
    assert.equal(received[0].workspace, 'sock-demo')
  } finally {
    await new Promise(resolve => server.close(resolve))
    try {
      fs.unlinkSync(sockPath)
    } catch {
      // ignore
    }
  }
})
