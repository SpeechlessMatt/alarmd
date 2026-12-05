import assert from 'node:assert/strict'
import fs from 'node:fs'
import net from 'node:net'
import os from 'node:os'
import path from 'node:path'

import { apply } from '../index.js'

const socketPath = path.join(os.tmpdir(), `dsh-alarmd-test-${process.pid}.sock`)
try {
  fs.unlinkSync(socketPath)
} catch {}

const received = []
let serverSocket = null
let nextId = 1

const server = net.createServer((socket) => {
  serverSocket = socket
  socket.setEncoding('utf8')
  let buffer = ''
  socket.on('data', (chunk) => {
    buffer += chunk
    let index
    while ((index = buffer.indexOf('\n')) >= 0) {
      const line = buffer.slice(0, index)
      buffer = buffer.slice(index + 1)
      if (!line) continue
      received.push(line)
      if (line.startsWith('AT ')) {
        const id = `a${nextId++}`
        socket.write(`OK id=${id} next=${line.split(' ')[1]}\n`)
      } else if (line.startsWith('CANCEL ')) {
        socket.write(`OK id=${line.split(' ')[1]}\n`)
      }
    }
  })
})

await new Promise((resolve) => server.listen(socketPath, resolve))

const tasks = []
const disposers = []
let drives = 0

const ctx = {
  logger: { info() {}, warn() {}, error() {} },
  schedule: {
    runtime: {
      tasks: () => tasks,
      requestDrive: () => {
        drives += 1
      },
    },
    isExecutionActive: () => false,
  },
  effect: (fn) => {
    const dispose = fn()
    if (typeof dispose === 'function') disposers.push(dispose)
  },
}

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms))

const waitFor = async (predicate, timeoutMs = 3000) => {
  const deadline = Date.now() + timeoutMs
  while (Date.now() < deadline) {
    if (predicate()) return
    await sleep(20)
  }
  throw new Error('timeout waiting for condition')
}

apply(ctx, { socket: socketPath, pollMs: 40 })

const first = Date.now() + 60_000
tasks.push({
  status: 'active',
  record: { id: 't1', scheduledAt: new Date(first).toISOString() },
})

await waitFor(() => received.some((line) => line.startsWith('AT ')))
assert.match(received.find((line) => line.startsWith('AT ')), /^AT \d+ notify$/)
await sleep(120)
assert.ok(serverSocket, 'client connected')

const firstAts = received.filter((line) => line.startsWith('AT ')).length
assert.equal(firstAts, 1, 'one AT after the first registration')

const second = Date.now() + 120_000
tasks[0].record.scheduledAt = new Date(second).toISOString()

await waitFor(() => received.some((line) => line.startsWith('CANCEL ')))
await waitFor(
  () => received.filter((line) => line.startsWith('AT ')).length >= 2,
)
const ats = received.filter((line) => line.startsWith('AT '))
assert.match(ats.at(-1), new RegExp(`^AT ${second} notify$`))

serverSocket.write('DUE id=a2 at=0\n')
await waitFor(() => drives > 0)

for (const dispose of disposers) dispose()
await new Promise((resolve) => {
  if (serverSocket.destroyed) {
    resolve()
  } else {
    serverSocket.on('close', resolve)
    serverSocket.destroy()
  }
})
server.close()
try {
  fs.unlinkSync(socketPath)
} catch {}

console.log('ok')
