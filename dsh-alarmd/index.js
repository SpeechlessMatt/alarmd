import net from 'node:net'

const DEFAULTS = {
  socket: '/run/alarmd/client.sock',
  pollMs: 5000,
  reconnectMinMs: 1000,
  reconnectMaxMs: 30000,
}

/**
 * Bridge DSH's schedule service to alarmd.
 *
 * alarmd owns the kernel alarm timer and the wake lock.  This plugin only:
 *   1. computes the next wall-clock deadline from DSH's active tasks;
 *   2. registers it as `AT <wall_ms> notify` on alarmd's client socket;
 *   3. on `DUE`, calls the schedule runtime's requestDrive() and re-registers.
 *
 * It deliberately uses notify only: the client socket never allows exec/signal.
 */
export const name = 'dsh-alarmd'
export const inject = ['schedule']

export function apply(ctx, config = {}) {
  const socketPath =
    typeof config.socket === 'string' && config.socket.length > 0
      ? config.socket
      : DEFAULTS.socket
  const pollMs =
    Number.isFinite(config.pollMs) && config.pollMs > 0
      ? Math.max(100, Math.floor(config.pollMs))
      : DEFAULTS.pollMs
  const reconnectMinMs =
    Number.isFinite(config.reconnectMinMs) && config.reconnectMinMs > 0
      ? Math.max(100, Math.floor(config.reconnectMinMs))
      : DEFAULTS.reconnectMinMs
  const reconnectMaxMs =
    Number.isFinite(config.reconnectMaxMs) && config.reconnectMaxMs > 0
      ? Math.max(reconnectMinMs, Math.floor(config.reconnectMaxMs))
      : DEFAULTS.reconnectMaxMs

  let disposed = false
  let socket = null
  let connected = false
  let buffer = ''
  let current = null // { id, deadline }
  let request = null // { kind: 'at' | 'cancel', deadline?, at }
  let reconnectDelay = reconnectMinMs
  let reconnectTimer = null
  let followupTimer = null
  let lastDriveAt = 0

  const log = (level, message) => {
    const logger = ctx.logger
    if (logger && typeof logger[level] === 'function') {
      logger[level](`[dsh-alarmd] ${message}`)
    } else if (level === 'warn' || level === 'error') {
      console.warn(`[dsh-alarmd] ${message}`)
    }
  }

  const drive = () => {
    const now = Date.now()
    if (now - lastDriveAt < 1000) return
    lastDriveAt = now
    try {
      ctx.schedule?.runtime?.requestDrive?.()
      log('info', 'requestDrive() after wake')
    } catch (error) {
      log('warn', `requestDrive failed: ${String(error)}`)
    }
  }

  const scheduleFollowup = () => {
    if (followupTimer) clearTimeout(followupTimer)
    followupTimer = setTimeout(() => {
      followupTimer = null
      drive()
      poll()
    }, 1500)
    followupTimer.unref?.()
  }

  const send = (line) => {
    if (!connected || socket === null || socket.destroyed) return false
    try {
      socket.write(line)
      return true
    } catch (error) {
      log('warn', `socket write failed: ${String(error)}`)
      return false
    }
  }

  const computeNext = () => {
    const now = Date.now()
    let next = null
    let overdue = false
    let tasks = []

    try {
      tasks = ctx.schedule?.runtime?.tasks?.() ?? []
    } catch (error) {
      log('warn', `cannot read schedule tasks: ${String(error)}`)
      return { next: null, overdue: false }
    }

    for (const task of tasks) {
      if (!task || task.status !== 'active') continue
      const record = task.record
      if (!record || !record.id) continue
      const at = Date.parse(record.scheduledAt)
      if (!Number.isFinite(at)) continue
      if (ctx.schedule?.isExecutionActive?.(record.id)) continue
      if (at <= now + 100) {
        overdue = true
        continue
      }
      if (next === null || at < next) next = at
    }
    return { next, overdue }
  }

  const sendRequest = (kind, line, deadline) => {
    if (request !== null) return
    if (!send(line)) return
    request = { kind, deadline, at: Date.now() }
  }

  function poll() {
    if (disposed || !connected) return

    if (request !== null) {
      // Do not let a lost response wedge the bridge forever.
      if (Date.now() - request.at > 5000) request = null
      else return
    }

    const { next, overdue } = computeNext()
    if (overdue) drive()

    if (next === null) {
      if (current !== null) {
        const id = current.id
        current = null
        sendRequest('cancel', `CANCEL ${id}\n`)
      }
      return
    }

    if (current !== null && Math.abs(current.deadline - next) < 1000) return

    if (current !== null) {
      const id = current.id
      current = null
      sendRequest('cancel', `CANCEL ${id}\n`)
      return
    }

    const deadline = Math.max(next, Date.now() + 50)
    sendRequest('at', `AT ${deadline} notify\n`, deadline)
    if (request?.kind === 'at') {
      log('info', `registered wake at ${new Date(deadline).toISOString()}`)
    }
  }

  function handleLine(line) {
    if (line.startsWith('DUE ')) {
      log('info', line)
      current = null
      request = null
      drive()
      scheduleFollowup()
      return
    }

    if (line.startsWith('OK ')) {
      const done = request
      request = null
      if (done?.kind === 'at') {
        const match = /(?:^|\s)id=(\S+)/.exec(line)
        current = match ? { id: match[1], deadline: done.deadline } : null
        log('info', `job registered: ${current?.id ?? '?'}`)
      }
      poll()
      return
    }

    if (line.startsWith('ERR ')) {
      log('warn', `alarmd: ${line}`)
      request = null
      poll()
      return
    }

    if (line === 'PONG') return
  }

  function onData(chunk) {
    buffer += chunk
    let index
    while ((index = buffer.indexOf('\n')) >= 0) {
      const line = buffer.slice(0, index).replace(/\r$/, '')
      buffer = buffer.slice(index + 1)
      if (line) handleLine(line)
    }
  }

  function scheduleReconnect() {
    if (disposed || reconnectTimer !== null) return
    const delay = reconnectDelay
    reconnectDelay = Math.min(reconnectDelay * 2, reconnectMaxMs)
    reconnectTimer = setTimeout(() => {
      reconnectTimer = null
      connect()
    }, delay)
    reconnectTimer.unref?.()
  }

  function connect() {
    if (disposed || socket !== null) return
    const next = net.createConnection({ path: socketPath })
    socket = next
    next.setEncoding('utf8')

    next.on('connect', () => {
      connected = true
      reconnectDelay = reconnectMinMs
      buffer = ''
      current = null
      request = null
      log('info', `connected to ${socketPath}`)
      poll()
    })
    next.on('data', onData)
    next.on('error', (error) => {
      log('warn', `socket error: ${String(error)}`)
    })
    next.on('close', () => {
      connected = false
      if (socket === next) socket = null
      current = null
      request = null
      buffer = ''
      if (!disposed) {
        log('warn', 'alarmd disconnected; will retry')
        scheduleReconnect()
      }
    })
  }

  ctx.effect(() => {
    connect()
    const timer = setInterval(poll, pollMs)
    timer.unref?.()

    return () => {
      disposed = true
      clearInterval(timer)
      if (reconnectTimer !== null) clearTimeout(reconnectTimer)
      if (followupTimer !== null) clearTimeout(followupTimer)
      reconnectTimer = null
      followupTimer = null
      const id = current?.id
      current = null
      request = null
      if (id) send(`CANCEL ${id}\n`)
      if (socket !== null) {
        socket.destroy()
        socket = null
      }
      connected = false
    }
  })
}
