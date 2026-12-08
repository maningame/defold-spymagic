#!/usr/bin/env node
// Web part of test/live.sh: the example bundle against the real server in headless Chromium. Watches the
// answers the page gets (preflight and posts); what the server wrote is checked in the project afterwards.
//
//   BUNDLE=<bundle dir> UUID=<device uuid> URL=<track url> node test/web/live.js

const fs = require('fs')
const os = require('os')
const path = require('path')
const { spawn } = require('child_process')
const { chromium } = require('playwright-core')

const ROOT = path.join(__dirname, '..', '..')
const BUNDLE = process.env.BUNDLE
const UUID = process.env.UUID
const URL_PREFIX = process.env.URL || 'https://spymagic.pro/track/'
const SITE = 'http://127.0.0.1:8791'

function findChrome() {
  if (process.env.CHROME) {
    return process.env.CHROME
  }

  const cache = path.join(os.homedir(), '.cache', 'ms-playwright')
  const dirs = fs.readdirSync(cache).filter((name) => name.startsWith('chromium_headless_shell-')).sort()
  return path.join(cache, dirs[dirs.length - 1], 'chrome-headless-shell-linux64', 'chrome-headless-shell')
}

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms))

async function main() {
  const server = spawn(process.execPath, [path.join(ROOT, 'tools', 'mock_server.js'), '--port', '8790', '--log',
    '/dev/null', '--static', BUNDLE, '--static-port', '8791'], { stdio: 'ignore' })
  await sleep(500)

  const browser = await chromium.launch({
    executablePath: findChrome(),
    args: ['--use-angle=swiftshader', '--enable-unsafe-swiftshader', '--ignore-gpu-blocklist'],
  })
  const context = await browser.newContext()
  const page = await context.newPage()
  const answers = []
  const failures = []

  page.on('response', (response) => {
    if (response.url().startsWith(URL_PREFIX)) {
      answers.push(`${response.request().method()} ${response.status()}`)
    }
  })
  page.on('requestfailed', (request) => {
    if (request.url().startsWith(URL_PREFIX)) {
      failures.push(`${request.method()} ${request.failure().errorText}`)
    }
  })
  page.on('console', (message) => {
    if (message.type() === 'error' || /SpyMagic/.test(message.text())) {
      console.log(`    [page] ${message.text()}`)
    }
  })

  await page.route('**/index.html', async (route) => {
    const response = await route.fetch()
    const html = (await response.text()).replace(
      '</head>',
      `<script>spymagic.start({ uuid: "${UUID}", platform: 5 }); spymagic.track("page_open", { tab: 1 });` +
        `var attach = spymagic._attach; spymagic._attach = function () { window.e2e_attached = true; ` +
        `return attach.apply(this, arguments) }</script></head>`
    )
    await route.fulfill({ response, body: html })
  })

  await page.goto(`${SITE}/index.html`)
  await page.waitForFunction(() => window.e2e_attached === true, null, { timeout: 30000 })

  // init and page_open from the page, then the engine batches; register and purchase are urgent
  const start = Date.now()

  while (Date.now() - start < 20000 && answers.filter((answer) => answer.startsWith('POST')).length < 3) {
    await sleep(200)
  }

  await page.evaluate(() => spymagic.track('after_attach', { x: 1 }))
  await page.close({ runBeforeUnload: true })
  await sleep(3000)
  await browser.close()
  server.kill()

  const posts = answers.filter((answer) => answer.startsWith('POST'))
  const preflights = answers.filter((answer) => answer.startsWith('OPTIONS'))
  console.log(`preflight: ${preflights.join(', ') || 'none seen'}`)
  console.log(`posts: ${posts.join(', ') || 'none'}`)
  console.log(`failed requests: ${failures.join(', ') || 'none'}`)
  console.log('after_attach left with keepalive on close: check it in the project')

  const ok = posts.length >= 3 && posts.every((answer) => answer === 'POST 204') && failures.length === 0
  console.log(ok ? 'web live: ok' : 'web live: FAIL')
  process.exit(ok ? 0 : 1)
}

main().catch((error) => {
  console.error(error)
  process.exit(1)
})
