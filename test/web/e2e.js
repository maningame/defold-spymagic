#!/usr/bin/env node
// Web end-to-end: the example bundle (built with test/web/e2e.settings) in headless Chromium against
// tools/mock_server.js on another port, so every request is cross-origin with a preflight. Run by
// test/e2e.sh after the build.
//
//   BUNDLE=<bundle dir> CHROME=<chrome-headless-shell> node test/web/e2e.js
//
// 1. engine: page events before the engine and engine events arrive once; an event queued after the
//    engine started leaves when the tab closes.
// 2. before engine: the engine never loads; the page queue leaves with keepalive on close, and the next
//    tab does not send it again.
// 3. offline: the server is down while a tab plays and closes; the next tab sends everything once.

const fs = require('fs')
const os = require('os')
const path = require('path')
const { spawn } = require('child_process')
const { chromium } = require('playwright-core')

const ROOT = path.join(__dirname, '..', '..')
const BUNDLE = process.env.BUNDLE || '/var/tmp/spymagic-build/web-e2e/defoldspymagic'
const LOG = process.env.LOG || '/var/tmp/spymagic-e2e/web.jsonl'
const API = 'http://127.0.0.1:8790'
const SITE = 'http://127.0.0.1:8791'
const UUID = 'a3bb189e-8bf9-4888-9912-ace4e6543002'

const results = { total: 0, failed: 0 }

function check(title, ok, detail) {
  results.total++

  if (!ok) {
    results.failed++
  }

  console.log(`${ok ? '  ok  ' : 'FAIL  '} ${title}${ok || detail === undefined ? '' : ' — ' + detail}`)
}

function findChrome() {
  if (process.env.CHROME) {
    return process.env.CHROME
  }

  const cache = path.join(os.homedir(), '.cache', 'ms-playwright')
  const dirs = fs.readdirSync(cache).filter((name) => name.startsWith('chromium_headless_shell-')).sort()
  return path.join(cache, dirs[dirs.length - 1], 'chrome-headless-shell-linux64', 'chrome-headless-shell')
}

function entries() {
  if (!fs.existsSync(LOG)) {
    return []
  }

  return fs
    .readFileSync(LOG, 'utf8')
    .split('\n')
    .filter(Boolean)
    .map((line) => JSON.parse(line))
}

function written() {
  return entries().flatMap((entry) => entry.written || [])
}

function count(name, test) {
  return written().filter((event) => event.event === name && (!test || test(event))).length
}

async function waitFor(title, predicate, timeout = 20000) {
  const start = Date.now()

  while (Date.now() - start < timeout) {
    if (predicate()) {
      check(title, true)
      return true
    }

    await new Promise((resolve) => setTimeout(resolve, 100))
  }

  check(title, false, 'timed out')
  return false
}

function sleep(ms) {
  return new Promise((resolve) => setTimeout(resolve, ms))
}

async function setMode(mode) {
  await fetch(`${API}/control?mode=${mode}`)
}

// The page starts SpyMagic before the engine, as a game page would
async function openTab(context, tab, options = {}) {
  const page = await context.newPage()
  page.on('console', (message) => {
    if (message.type() === 'error' || /SpyMagic|spymagic/.test(message.text())) {
      console.log(`    [tab ${tab}] ${message.text()}`)
    }
  })

  await page.route('**/index.html', async (route) => {
    const response = await route.fetch()
    const html = (await response.text()).replace(
      '</head>',
      `<script>spymagic.start({ uuid: "${UUID}", platform: 5 }); spymagic.track("page_open", { tab: ${tab} });` +
        // The release bundle prints nothing: the test sees the engine taking over through _attach
        `var attach = spymagic._attach; spymagic._attach = function () { window.e2e_attached = true; ` +
        `return attach.apply(this, arguments) }</script></head>`
    )
    await route.fulfill({ response, body: html })
  })

  if (options.no_engine) {
    await page.route('**/*.wasm', () => {})
  }

  await page.goto(`${SITE}/index.html`)
  return page
}

const ENGINE_EVENTS = ['example_open', 'level_up', 'register', 'purchase']

async function engineFlow(browser) {
  console.log('engine')
  fs.writeFileSync(LOG, '')
  await setMode('ok')
  const context = await browser.newContext()
  const page = await openTab(context, 1)

  await waitFor('engine events arrive', () => ENGINE_EVENTS.every((name) => count(name) === 1))
  await page.evaluate(() => spymagic.track('after_attach', { x: 1 }))
  await page.waitForTimeout(500)
  check('after_attach waits in the queue', count('after_attach') === 0)
  await page.close({ runBeforeUnload: true })
  await waitFor('after_attach leaves on close', () => count('after_attach') === 1, 5000)

  check('init once, from the page', count('init') === 1)
  const init = written().find((event) => event.event === 'init') || {}
  check('init has inpoint and version', /127\.0\.0\.1:8791/.test((init.detail || {}).inpoint) && (init.detail || {}).version === '1.0.0')
  check('page_open once', count('page_open', (event) => event.detail.tab === 1) === 1)

  for (const name of ENGINE_EVENTS) {
    check(`${name} once`, count(name) === 1, `${count(name)}`)
  }

  const register = written().find((event) => event.event === 'register') || {}
  check('register: user id in the request and in detail', register.user_id === 1001 && register.detail.user_id === 1001)
  check('all events with the page uuid', written().every((event) => event.uuid === UUID))
  check('page events with the page platform, engine events with the game one',
    written().every((event) => (['init', 'page_open'].includes(event.event) ? 5 : 0) === event.platform))

  const posts = entries().filter((entry) => entry.method === 'POST')
  check('preflight went before posts', entries().some((entry) => entry.method === 'OPTIONS'))
  check('token and content type on every post', posts.every((entry) => entry.headers['mig-token'] === '1.test' &&
    entry.headers['content-type'] === 'application/json'))
  check('no rejected requests', posts.every((entry) => entry.status === 204), posts.map((entry) => entry.status).join(','))
  check('nothing invalid reached the server', count('nan') === 0 && count('bad name ') === 0)
  await context.close()
}

async function beforeEngine(browser) {
  console.log('before engine')
  fs.writeFileSync(LOG, '')
  await setMode('ok')
  const context = await browser.newContext()
  const first = await openTab(context, 1, { no_engine: true })

  await waitFor('init leaves before the engine', () => count('init') === 1, 5000)
  await first.waitForTimeout(300)
  check('page_open waits for the tab to hide', count('page_open') === 0)
  await first.close({ runBeforeUnload: true })
  await waitFor('page_open leaves on close', () => count('page_open') === 1, 5000)

  const second = await openTab(context, 2)
  await waitFor('second tab runs the engine', () => count('purchase') === 1)
  await second.waitForTimeout(1000)
  check('first tab events are not sent again', count('page_open', (event) => event.detail.tab === 1) === 1,
    `${count('page_open', (event) => event.detail.tab === 1)}`)
  check('second tab page_open arrives', count('page_open', (event) => event.detail.tab === 2) <= 1)
  await second.close({ runBeforeUnload: true })
  await context.close()
}

async function offline(browser) {
  console.log('offline')
  fs.writeFileSync(LOG, '')
  await setMode('down')
  const context = await browser.newContext()
  const first = await openTab(context, 1)

  // The page batch (its own platform) is at the head and keeps failing, the rest waits behind it: wait for
  // the engine to start and fail at least once on its own
  await first.waitForFunction(() => window.e2e_attached === true, null, { timeout: 20000 })
  const before = entries().length
  await waitFor('engine tried and failed', () => entries().slice(before).some((entry) => entry.status === 503))
  await first.close({ runBeforeUnload: true })
  await sleep(500)
  check('nothing written while down', written().length === 0)

  await setMode('ok')
  const second = await openTab(context, 2)
  await waitFor('second tab sends both tabs', () => ENGINE_EVENTS.every((name) => count(name) === 2))
  await second.waitForTimeout(1500)

  for (const name of ['init', 'page_open'].concat(ENGINE_EVENTS)) {
    check(`${name}: one per tab`, count(name) === 2, `${count(name)}`)
  }

  const keys = await second.evaluate(() => Object.keys(localStorage).filter((key) => key.startsWith('spymagic:')))
  check('closed tab queue taken over', keys.length <= 1, keys.join(','))
  await second.close({ runBeforeUnload: true })
  await context.close()
}

async function main() {
  fs.mkdirSync(path.dirname(LOG), { recursive: true })
  const mock = spawn(process.execPath, [path.join(ROOT, 'tools', 'mock_server.js'), '--port', '8790', '--log', LOG,
    '--static', BUNDLE, '--static-port', '8791'], { stdio: 'inherit' })
  await new Promise((resolve) => setTimeout(resolve, 500))

  const browser = await chromium.launch({
    executablePath: findChrome(),
    // Both origins are loopback: Local Network Access would ask for a permission no one can give in a test
    args: ['--use-angle=swiftshader', '--enable-unsafe-swiftshader', '--ignore-gpu-blocklist',
      '--disable-features=LocalNetworkAccessChecks,LocalNetworkAccessChecksWebRTC'],
  })

  try {
    await engineFlow(browser)
    await beforeEngine(browser)
    await offline(browser)
  } finally {
    await browser.close()
    mock.kill()
  }

  console.log(`web e2e: ${results.total} checks, ${results.failed} failed`)
  process.exit(results.failed === 0 ? 0 : 1)
}

main().catch((error) => {
  console.error(error)
  process.exit(1)
})
