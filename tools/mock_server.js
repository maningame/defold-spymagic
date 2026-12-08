#!/usr/bin/env node
// Stand-in for spymagic.pro/track/ in tests: answers the way the real server does (SPEC.md) and writes
// every request to a log, one JSON line each.
//
//   node tools/mock_server.js --port 8790 --log /var/tmp/spymagic-e2e/requests.jsonl [--mode ok|down]
//                             [--static <dir> --static-port 8791]
//
// Modes: ok answers 204, down answers 503. GET /control?mode=down switches at run time.
// With --static it also serves a web bundle on its own port, so requests from the page are cross-origin
// with a preflight, as in production.

const fs = require('fs')
const http = require('http')
const path = require('path')

const UUID = /^[0-9a-f]{8}-[0-9a-f]{4}-[1-5][0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/i

const args = {}

for (let i = 2; i < process.argv.length; i += 2) {
  args[process.argv[i].replace(/^--/, '')] = process.argv[i + 1]
}

const port = Number(args.port || 8790)
const log = args.log || '/var/tmp/spymagic-e2e/requests.jsonl'
let mode = args.mode || 'ok'

fs.mkdirSync(path.dirname(log), { recursive: true })

function record(entry) {
  fs.appendFileSync(log, JSON.stringify(entry) + '\n')
}

function cors(req, res) {
  const origin = req.headers.origin

  if (origin) {
    res.setHeader('Access-Control-Allow-Origin', origin)
    res.setHeader('Access-Control-Allow-Credentials', 'true')
    res.setHeader('Access-Control-Allow-Headers', 'Content-Type, Mig-Token')
    res.setHeader('Access-Control-Allow-Methods', 'POST, OPTIONS')
  }
}

// The answer of the SpyMagic server for this body: status and what it would write
function judge(headers, raw) {
  if (mode === 'down') {
    return { status: 503, written: [] }
  }

  const token = headers['mig-token']

  if (!token || !/^\d+\..+/.test(token)) {
    return { status: 401, written: [] }
  }

  let body

  try {
    body = JSON.parse(raw)
  } catch (error) {
    return { status: 400, written: [], problem: 'bad json' }
  }

  if (!body.uuid) {
    return { status: 400, written: [], problem: 'no uuid' }
  }

  const events = body.format ? body.events || [] : [{ event: body.event, detail: body.detail, sid: body.sid }]
  const written = []

  for (const event of events) {
    if (typeof event !== 'object' || event === null || typeof event.event !== 'string') {
      return { status: 500, written, problem: 'not an event' }
    }

    if (event.event.trim() === '') {
      continue
    }

    const user_id = body.user_id || (event.detail && event.detail.user_id) || 0

    if ((event.event === 'register' || event.event === 'auth') && !user_id) {
      return { status: 400, written, problem: event.event + ' without user_id' }
    }

    // The real server answers 204 and writes nothing for such a uuid
    if (!UUID.test(body.uuid)) {
      continue
    }

    written.push({ uuid: body.uuid, user_id, platform: body.platform || 0, sid: event.sid, event: event.event,
      detail: event.detail, time: event.time })
  }

  return { status: 204, written }
}

const server = http.createServer((req, res) => {
  cors(req, res)

  if (req.method === 'OPTIONS') {
    record({ at: Date.now(), method: 'OPTIONS', url: req.url })
    res.writeHead(204)
    res.end()
    return
  }

  if (req.method === 'GET' && req.url.startsWith('/control')) {
    const wanted = new URL(req.url, 'http://x').searchParams.get('mode')

    if (wanted) {
      mode = wanted
    }

    res.writeHead(200, { 'Content-Type': 'text/plain' })
    res.end(mode)
    return
  }

  const chunks = []
  req.on('data', (chunk) => chunks.push(chunk))
  req.on('end', () => {
    const raw = Buffer.concat(chunks).toString('utf8')
    const verdict = judge(req.headers, raw)

    record({
      at: Date.now(),
      method: req.method,
      url: req.url,
      mode,
      status: verdict.status,
      problem: verdict.problem,
      headers: {
        'content-type': req.headers['content-type'],
        'mig-token': req.headers['mig-token'],
        'user-agent': req.headers['user-agent'],
        cookie: req.headers.cookie,
      },
      bytes: Buffer.byteLength(raw),
      body: raw,
      written: verdict.written,
    })

    if (verdict.status === 204) {
      res.setHeader('Set-Cookie', 'mig_uid=test; Path=/; SameSite=None; Secure')
    }

    res.writeHead(verdict.status)
    res.end()
  })
})

server.listen(port, '127.0.0.1', () => {
  console.log(`mock spymagic on http://127.0.0.1:${port}/track/, mode ${mode}, log ${log}`)
})

if (args.static) {
  const root = path.resolve(args.static)
  const types = { '.html': 'text/html', '.js': 'text/javascript', '.wasm': 'application/wasm', '.json': 'application/json' }

  http
    .createServer((req, res) => {
      const file = path.join(root, decodeURIComponent(new URL(req.url, 'http://x').pathname))

      if (!file.startsWith(root) || !fs.existsSync(file) || fs.statSync(file).isDirectory()) {
        res.writeHead(404)
        res.end()
        return
      }

      res.writeHead(200, { 'Content-Type': types[path.extname(file)] || 'application/octet-stream' })
      fs.createReadStream(file).pipe(res)
    })
    .listen(Number(args['static-port'] || 8791), '127.0.0.1')
}
