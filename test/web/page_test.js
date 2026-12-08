#!/usr/bin/env node
// The page script (res/web/spymagic/spymagic.js) in node: fake fetch, localStorage and document, no
// browser. Checks SPEC.md rules on the page side: validation, the queue before the engine, closing the tab
// and the handover to the native core.
//
//   node test/web/page_test.js

const fs = require('fs')
const path = require('path')
const vm = require('vm')

const SOURCE = fs.readFileSync(path.join(__dirname, '..', '..', 'spymagic', 'res', 'web', 'spymagic', 'spymagic.js'), 'utf8')
const UUID = 'A3BB189E-8BF9-4888-9912-ACE4E6543002'

const results = { total: 0, failed: 0 }

function check(title, ok, detail) {
  results.total++

  if (!ok) {
    results.failed++
  }

  console.log(`${ok ? '  ok  ' : 'FAIL  '} ${title}${ok || detail === undefined ? '' : ' — ' + detail}`)
}

function makePage(options = {}) {
  const storage = new Map(options.storage || [])
  const listeners = {}
  const requests = []
  const warnings = []

  const context = {
    SPYMAGIC_CONFIG: { url: 'https://spymagic.test/track/', token: '7.token', cookies: true, version: '2.0.0' },
    crypto: require('crypto').webcrypto,
    navigator: options.navigator || {},
    location: { href: 'https://game.test/play?from=ad' },
    document: {
      visibilityState: 'visible',
      referrer: 'https://portal.test/',
      addEventListener(type, listener) {
        ;(listeners[type] = listeners[type] || []).push(listener)
      },
    },
    localStorage: {
      getItem: (key) => (storage.has(key) ? storage.get(key) : null),
      setItem: (key, value) => storage.set(key, String(value)),
      removeItem: (key) => storage.delete(key),
      key: (index) => Array.from(storage.keys())[index] || null,
      get length() {
        return storage.size
      },
    },
    fetch(url, init) {
      const request = { url, init, body: JSON.parse(init.body) }
      requests.push(request)
      return new Promise((resolve) => {
        request.answer = (status) => resolve({ status })
      })
    },
    console: { warn: (message) => warnings.push(message), error: () => {} },
    addEventListener(type, listener) {
      ;(listeners[type] = listeners[type] || []).push(listener)
    },
    setTimeout,
    clearTimeout,
    TextEncoder,
    AbortController,
    Uint8Array,
    Promise,
  }

  context.window = context
  vm.createContext(context)
  vm.runInContext(SOURCE, context)

  return {
    spymagic: context.spymagic,
    storage,
    requests,
    warnings,
    hide() {
      context.document.visibilityState = 'hidden'
      ;(listeners.visibilitychange || []).forEach((listener) => listener())
    },
    pagehide() {
      ;(listeners.pagehide || []).forEach((listener) => listener())
    },
    saved() {
      for (const [key, value] of storage) {
        if (key.startsWith('spymagic:')) {
          return value.slice(value.indexOf('\n') + 1)
        }
      }

      return null
    },
  }
}

const tick = () => new Promise((resolve) => setTimeout(resolve, 0))

async function testStart() {
  const page = makePage()
  const spymagic = page.spymagic

  check('start refuses a bad uuid', !spymagic.start({ uuid: 'null' }) && !spymagic.start({ uuid: '6f1c2b3a-4d5e-0f60-8a7b-9c0d1e2f3a4b' }))
  check('start refuses a bad platform', !spymagic.start({ uuid: UUID, platform: 128 }))
  check('start', spymagic.start({ uuid: UUID, platform: 5, detail: { screen: '1x1', version: 'game' } }))
  check('start only once', !spymagic.start({ uuid: UUID }))

  const init = page.requests[0]
  check('init goes at once', page.requests.length === 1 && init.body.events[0].event === 'init')
  check('init request', init.url === 'https://spymagic.test/track/' && init.init.method === 'POST' &&
    init.init.headers['Mig-Token'] === '7.token' && init.init.headers['Content-Type'] === 'application/json' &&
    init.init.keepalive === true && init.init.credentials === 'include')
  check('envelope', init.body.format === 1 && init.body.uuid === UUID.toLowerCase() && init.body.platform === 5 &&
    init.body.user_id === 0)
  const detail = init.body.events[0].detail
  check('init detail: page fields, the game may override', detail.inpoint === 'https://game.test/play?from=ad' &&
    detail.referer === 'https://portal.test/' && detail.version === 'game' && detail.screen === '1x1')
  check('sid and time', init.body.events[0].sid === 1 && Math.abs(init.body.events[0].time - Date.now() / 1000) < 5)
}

async function testValidation() {
  const page = makePage()
  const spymagic = page.spymagic
  const refused = [
    [''],
    [' click'],
    ['click '],
    ['cl\tick'],
    ['a'.repeat(101)],
    ['\ud800x'],
    ['click', 'text'],
    ['click', { text: 'bad \ud800' }],
    ['click', { big: 'x'.repeat(32768) }],
  ]

  check('bad events refused', refused.every((args) => spymagic.track.apply(null, args) === false))
  check('refusals are warned', page.warnings.length === refused.length)
  check('good events accepted', spymagic.track('a'.repeat(100)) && spymagic.track('клик', { emoji: '😀' }) &&
    spymagic.track('list', [1, 2]))
}

async function testQueueAndHide() {
  const page = makePage()
  const spymagic = page.spymagic

  spymagic.track('early', { n: 1 })
  check('nothing goes before start', page.requests.length === 0)
  check('saved before start', /^spymagic 1 0\n0 0 \{"sid":1,"event":"early","detail":\{"n":1\},"time":\d+\}\n$/.test(page.saved()),
    JSON.stringify(page.saved()))

  spymagic.start({ uuid: UUID, platform: 3 })
  page.requests[0].answer(204)
  await tick()
  check('init and early events go together', page.requests[0].body.events.map((event) => event.event).join() === 'early,init')
  check('early events take the identity of start', page.requests[0].body.platform === 3)
  check('sent events leave the queue', page.saved() === null)

  spymagic.track('page_open', { tab: 1 })
  spymagic.track('second')
  check('plain events wait', page.requests.length === 1)

  page.hide()
  check('hidden tab sends with keepalive', page.requests.length === 2 && page.requests[1].init.keepalive === true &&
    page.requests[1].body.events.length === 2)
  check('saved as in flight', page.saved().startsWith('spymagic 1 2\n'))
  page.pagehide()
  check('one request at a time', page.requests.length === 2)
}

async function testFailing() {
  const page = makePage()
  const spymagic = page.spymagic

  spymagic.start({ uuid: UUID })
  page.requests[0].answer(503)
  await tick()
  check('failed init stays', page.saved().split('\n').length === 3)

  page.hide()
  check('hidden tab tries again', page.requests.length === 2)
  check('while failing the request is not counted as delivered', page.saved().startsWith('spymagic 1 0\n'))
}

async function testConsent() {
  const page = makePage()
  const spymagic = page.spymagic

  spymagic.set_consent(spymagic.CONSENT_PENDING)
  spymagic.start({ uuid: UUID })
  spymagic.track('waits')
  check('pending: nothing sent, nothing saved', page.requests.length === 0 && page.saved() === null)

  spymagic.set_consent(spymagic.CONSENT_GRANTED)
  check('granted: what waited goes', page.requests.length === 1 && page.requests[0].body.events.length === 2)

  spymagic.set_consent(spymagic.CONSENT_DENIED)
  check('denied: the queue is erased', page.saved() === null)
  check('denied: nothing is collected', spymagic.track('nope') === false)
  check('bad consent refused', spymagic.set_consent(7) === false)
}

async function testCookies() {
  const page = makePage()
  page.spymagic.start({ uuid: UUID, cookies: false })
  check('cookies off', page.requests[0].init.credentials === 'omit')
}

async function testAttach() {
  const page = makePage()
  const spymagic = page.spymagic
  const calls = []
  const core = {
    response: (id, status) => calls.push(['response', id, status]),
    hide: () => calls.push(['hide']),
    track: (name, detail, urgent) => calls.push(['track', name, detail, urgent]),
    consent: (consent) => calls.push(['consent', consent]),
    adopt: (queue) => calls.push(['adopt', queue]),
  }

  spymagic.set_consent(spymagic.CONSENT_GRANTED)
  spymagic.start({ uuid: UUID, platform: 5, cookies: false })
  spymagic.track('page_open', { tab: 1 })

  const handover = spymagic._attach(core).split('\n')
  check('handover: sid, init sent, consent, cookies', handover[0] === '3' && handover[1] === '1' && handover[2] === '1' &&
    handover[3] === '0')
  check('handover: inpoint and referer', handover[4] === 'https://game.test/play?from=ad' && handover[5] === 'https://portal.test/')
  check('handover: the queue with init in flight', handover[6] === 'spymagic 1 1' && /"event":"init"/.test(handover[7]) &&
    /"event":"page_open"/.test(handover[8]), handover.slice(6).join(' | '))

  spymagic.track('after', { x: 1 }, true)
  check('after attach events go to the core', JSON.stringify(calls.pop()) === JSON.stringify(['track', 'after', '{"x":1}', true]))
  spymagic.set_consent(spymagic.CONSENT_DENIED)
  check('consent goes to the core', JSON.stringify(calls.pop()) === JSON.stringify(['consent', 2]))
  page.hide()
  check('hide goes to the core', JSON.stringify(calls.pop()) === JSON.stringify(['hide']))

  check('core saves under the tab key', spymagic._save('spymagic 1 0\n1 2 {}\n') && page.saved() === 'spymagic 1 0\n1 2 {}\n')
  spymagic._erase()
  check('core erases the tab key', page.saved() === null)

  spymagic._configure('', '9.other', true)
  spymagic._send(42, '{"format":1}', true)
  const request = page.requests[page.requests.length - 1]
  check('core requests: default url, new token, keepalive', request.url === 'https://spymagic.pro/track/' &&
    request.init.headers['Mig-Token'] === '9.other' && request.init.keepalive === true && request.init.credentials === 'include')
  request.answer(204)
  await tick()
  check('answers go to the core', JSON.stringify(calls.pop()) === JSON.stringify(['response', 42, 204]))
}

async function testAdoptWithoutLocks() {
  const old = Date.now() - 11 * 60 * 1000
  const page = makePage({
    storage: [
      ['spymagic:dead', `${old}\nspymagic 1 0\n0 0 {"sid":1,"event":"old","time":1}\n`],
      ['spymagic:alive', `${Date.now()}\nspymagic 1 0\n0 0 {"sid":1,"event":"young","time":1}\n`],
      ['other', 'x'],
    ],
  })
  const adopted = []
  page.spymagic._attach({ adopt: (queue) => adopted.push(queue) })
  await tick()
  check('a queue untouched for 10 minutes is taken', adopted.length === 1 && /"old"/.test(adopted[0]))
  check('taken key removed, the young one left', !page.storage.has('spymagic:dead') && page.storage.has('spymagic:alive'))
}

async function testAdoptWithLocks() {
  const held = new Set(['spymagic:alive'])
  const navigator = {
    locks: {
      request(name, options, callback) {
        if (typeof options === 'function') {
          held.add(name)
          return options()
        }

        return Promise.resolve(callback(held.has(name) ? null : { name }))
      },
    },
  }
  const page = makePage({
    navigator,
    storage: [
      ['spymagic:dead', `${Date.now()}\nspymagic 1 0\n0 0 {"sid":1,"event":"dead","time":1}\n`],
      ['spymagic:alive', `${Date.now()}\nspymagic 1 0\n0 0 {"sid":1,"event":"alive","time":1}\n`],
    ],
  })
  const adopted = []
  page.spymagic._attach({ adopt: (queue) => adopted.push(queue) })
  await tick()
  await tick()
  check('with Web Locks: a closed tab is taken at once', adopted.length === 1 && /"dead"/.test(adopted[0]))
  check('with Web Locks: a live tab is left alone', page.storage.has('spymagic:alive'))
}

async function testBatches() {
  const page = makePage()
  const spymagic = page.spymagic

  for (let i = 0; i < 40; i++) {
    spymagic.track('e' + i)
  }

  spymagic.start({ uuid: UUID })
  check('batch of at most 30 events', page.requests[0].body.events.length === 30)
  page.requests[0].answer(204)
  await tick()
  check('the rest goes after the answer', page.requests.length === 2 && page.requests[1].body.events.length === 11)
}

async function main() {
  await testStart()
  await testValidation()
  await testQueueAndHide()
  await testFailing()
  await testConsent()
  await testCookies()
  await testAttach()
  await testAdoptWithoutLocks()
  await testAdoptWithLocks()
  await testBatches()

  console.log(`page: ${results.total} checks, ${results.failed} failed`)
  process.exit(results.failed === 0 ? 0 : 1)
}

main()
