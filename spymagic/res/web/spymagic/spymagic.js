// SpyMagic page script (maningame/defold-spymagic). The engine template loads it in <head>, before the
// engine.
//
// Before the engine starts it collects page events itself: spymagic.start sends init at once, the rest
// goes with keepalive when the tab is hidden. When the engine starts, the native core takes over
// (_attach): it gets what is left, and from then on this script only sends its requests, keeps its
// queue in localStorage and tells it the tab is being hidden. Rules: SPEC.md in the repository.
;(function () {
  'use strict'

  if (typeof window === 'undefined' || window.spymagic) {
    return
  }

  var config = window.SPYMAGIC_CONFIG || {}

  var DEFAULT_URL = 'https://spymagic.pro/track/'
  var KEY_PREFIX = 'spymagic:'
  var HEADER = 'spymagic 1 '
  var MAX_EVENT_NAME = 100
  var MAX_DETAIL = 32768
  var MAX_QUEUE_EVENTS = 500
  var MAX_BATCH_EVENTS = 30
  var MAX_BATCH_BYTES = 60000
  var MAX_USER_ID = 9007199254740992
  var ORPHAN_AGE = 10 * 60 * 1000
  var REQUEST_TIMEOUT = 30000
  var UUID = /^[0-9a-f]{8}-[0-9a-f]{4}-[1-5][0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/i

  var CONSENT_PENDING = 0
  var CONSENT_GRANTED = 1
  var CONSENT_DENIED = 2

  var encoder = typeof TextEncoder === 'function' ? new TextEncoder() : null

  var state = {
    url: config.url || DEFAULT_URL,
    token: config.token || '',
    cookies: config.cookies !== false,
    cookies_set: false,
    version: config.version || '',
    uuid: '',
    platform: 0,
    user_id: 0,
    consent: CONSENT_GRANTED,
    consent_set: false,
    next_sid: 1,
    init_sent: false,
    // Before the engine: { user_id, platform, json }
    events: [],
    drain: 0,
    in_flight: 0,
    // The last request failed: a keepalive request at closing time is not counted as delivered
    failing: false,
    core: null,
  }

  var key = KEY_PREFIX + makeTabId()

  // A tab holds its lock while it lives: a free lock means its saved queue belongs to nobody
  if (navigator.locks && navigator.locks.request) {
    try {
      navigator.locks.request(key, function () {
        return new Promise(function () {})
      })
    } catch (error) {}
  }

  function makeTabId() {
    var bytes = new Uint8Array(8)

    if (window.crypto && window.crypto.getRandomValues) {
      window.crypto.getRandomValues(bytes)
    } else {
      for (var i = 0; i < bytes.length; i++) {
        bytes[i] = Math.floor(Math.random() * 256)
      }
    }

    var id = ''

    for (var j = 0; j < bytes.length; j++) {
      id += (bytes[j] < 16 ? '0' : '') + bytes[j].toString(16)
    }

    return id
  }

  function warn(message) {
    if (typeof console !== 'undefined') {
      console.warn('SpyMagic: ' + message)
    }
  }

  function isInteger(value, min, max) {
    return typeof value === 'number' && isFinite(value) && Math.floor(value) === value && value >= min && value <= max
  }

  function byteLength(text) {
    if (encoder) {
      return encoder.encode(text).length
    }

    var length = 0

    for (var i = 0; i < text.length; i++) {
      var code = text.charCodeAt(i)

      if (code < 0x80) {
        length += 1
      } else if (code < 0x800) {
        length += 2
      } else if (code >= 0xd800 && code <= 0xdbff) {
        length += 4
        i++
      } else {
        length += 3
      }
    }

    return length
  }

  function hasLoneSurrogate(text) {
    for (var i = 0; i < text.length; i++) {
      var code = text.charCodeAt(i)

      if (code >= 0xd800 && code <= 0xdbff) {
        var next = text.charCodeAt(i + 1)

        if (!(next >= 0xdc00 && next <= 0xdfff)) {
          return true
        }

        i++
      } else if (code >= 0xdc00 && code <= 0xdfff) {
        return true
      }
    }

    return false
  }

  // JSON.stringify writes a lone surrogate as \udXXX, and PHP refuses the whole request with it
  function hasEscapedSurrogate(json) {
    for (var i = 0; i < json.length; i++) {
      if (json.charCodeAt(i) !== 92) {
        continue
      }

      if (json.charAt(i + 1) === 'u') {
        var code = parseInt(json.substr(i + 2, 4), 16)

        if (code >= 0xd800 && code <= 0xdfff) {
          return true
        }

        i += 5
      } else {
        i++
      }
    }

    return false
  }

  function checkName(name) {
    if (typeof name !== 'string' || name === '') {
      return 'event name is empty'
    }

    if (hasLoneSurrogate(name)) {
      return 'event name is not valid UTF-8'
    }

    if (byteLength(name) > MAX_EVENT_NAME) {
      return 'event name is longer than 100 bytes'
    }

    if (/[\x00-\x1f\x7f]/.test(name)) {
      return 'event name has control characters'
    }

    if (name.charAt(0) === ' ' || name.charAt(name.length - 1) === ' ') {
      return 'event name starts or ends with a space'
    }

    return null
  }

  function encodeDetail(detail) {
    if (detail === undefined || detail === null) {
      return { json: null }
    }

    if (typeof detail !== 'object') {
      return { error: 'detail is not a table' }
    }

    var json

    try {
      json = JSON.stringify(detail)
    } catch (error) {
      return { error: "detail can't be encoded: " + error.message }
    }

    if (typeof json !== 'string') {
      return { error: "detail can't be encoded" }
    }

    if (hasLoneSurrogate(json) || hasEscapedSurrogate(json)) {
      return { error: 'detail is not valid UTF-8' }
    }

    if (byteLength(json) > MAX_DETAIL) {
      return { error: 'detail is larger than 32768 bytes' }
    }

    return { json: json }
  }

  function serialize(events, in_flight) {
    var text = HEADER + in_flight + '\n'

    for (var i = 0; i < events.length; i++) {
      text += events[i].user_id + ' ' + events[i].platform + ' ' + events[i].json + '\n'
    }

    return text
  }

  function writeQueue(data) {
    try {
      localStorage.setItem(key, Date.now() + '\n' + data)
      return true
    } catch (error) {
      return false
    }
  }

  function eraseQueue() {
    try {
      localStorage.removeItem(key)
    } catch (error) {}
  }

  function readQueue(name) {
    var value = null

    try {
      value = localStorage.getItem(name)
    } catch (error) {}

    if (!value) {
      return null
    }

    var split = value.indexOf('\n')

    if (split < 0) {
      return null
    }

    return { time: parseInt(value.slice(0, split), 10) || 0, data: value.slice(split + 1) }
  }

  // Before the engine: the page queue in localStorage, so a tab closed offline leaves it to the next one
  function saveBuffer() {
    if (state.consent === CONSENT_PENDING) {
      return
    }

    if (state.consent === CONSENT_DENIED || state.events.length === 0) {
      eraseQueue()
      return
    }

    writeQueue(serialize(state.events, deliveredInFlight()))
  }

  function deliveredInFlight() {
    return state.failing ? 0 : state.in_flight
  }

  function takeBatch(events) {
    var first = events[0]
    var body =
      '{"format":1,"uuid":"' +
      state.uuid +
      '","user_id":' +
      first.user_id +
      ',"platform":' +
      first.platform +
      ',"events":['
    var bytes = byteLength(body) + 2
    var count = 0

    for (var i = 0; i < events.length && count < MAX_BATCH_EVENTS; i++) {
      var event = events[i]

      if (event.user_id !== first.user_id || event.platform !== first.platform) {
        break
      }

      var size = byteLength(event.json) + (count > 0 ? 1 : 0)

      if (count > 0 && bytes + size > MAX_BATCH_BYTES) {
        break
      }

      body += (count > 0 ? ',' : '') + event.json
      bytes += size
      count++
    }

    return { body: body + ']}', count: count }
  }

  function post(body, keepalive, done) {
    var finished = false
    var controller = typeof AbortController === 'function' ? new AbortController() : null
    var timer = setTimeout(function () {
      if (controller) {
        controller.abort()
      }

      finish(0)
    }, REQUEST_TIMEOUT)

    function finish(status) {
      if (finished) {
        return
      }

      finished = true
      clearTimeout(timer)
      done(status)
    }

    var options = {
      method: 'POST',
      headers: { 'Content-Type': 'application/json', 'Mig-Token': state.token },
      body: body,
      credentials: state.cookies ? 'include' : 'omit',
      keepalive: keepalive,
    }

    if (controller) {
      options.signal = controller.signal
    }

    try {
      fetch(state.url, options).then(
        function (response) {
          finish(response.status)
        },
        function () {
          finish(0)
        }
      )
    } catch (error) {
      finish(0)
    }
  }

  function isTransient(status) {
    return status === 0 || status === 408 || status === 429 || status >= 500
  }

  // Before the engine: urgent events and the hidden tab send, one request at a time, every one keepalive
  function sendBuffer(force) {
    if (!state.uuid || state.core || state.in_flight || state.consent !== CONSENT_GRANTED) {
      return
    }

    if (state.events.length === 0 || (!force && state.drain === 0)) {
      return
    }

    var batch = takeBatch(state.events)
    state.in_flight = batch.count
    saveBuffer()

    post(batch.body, true, function (status) {
      var count = state.in_flight
      state.in_flight = 0

      // Handed to the engine while in flight: the core counted these as delivered
      if (state.core) {
        return
      }

      state.failing = isTransient(status)

      if (!state.failing) {
        state.events.splice(0, count)
        state.drain = Math.max(0, state.drain - count)
      }

      saveBuffer()

      if (!isTransient(status)) {
        sendBuffer(false)
      }
    })
  }

  function bufferTrack(name, detail_json, urgent) {
    if (state.consent === CONSENT_DENIED) {
      return false
    }

    var json = '{"sid":' + state.next_sid + ',"event":' + JSON.stringify(name)

    if (detail_json !== null) {
      json += ',"detail":' + detail_json
    }

    json += ',"time":' + Math.floor(Date.now() / 1000) + '}'
    state.next_sid++
    state.events.push({ user_id: state.user_id, platform: state.platform, json: json })

    if (state.events.length > MAX_QUEUE_EVENTS) {
      state.events.splice(state.in_flight, 1)
      warn('page queue full, oldest event dropped')
    }

    if (urgent) {
      state.drain = state.events.length
    }

    saveBuffer()
    sendBuffer(false)
    return true
  }

  function setConsent(consent) {
    if (consent !== CONSENT_PENDING && consent !== CONSENT_GRANTED && consent !== CONSENT_DENIED) {
      warn('consent must be spymagic.CONSENT_PENDING, CONSENT_GRANTED or CONSENT_DENIED')
      return false
    }

    state.consent = consent
    state.consent_set = true

    if (state.core) {
      state.core.consent(consent)
      return true
    }

    if (consent === CONSENT_DENIED) {
      state.events = []
      state.drain = 0
    } else if (consent === CONSENT_GRANTED) {
      state.drain = state.events.length
    }

    saveBuffer()
    sendBuffer(false)
    return true
  }

  function onHide() {
    if (state.core) {
      state.core.hide()
      return
    }

    sendBuffer(true)
    saveBuffer()
  }

  function adopt(name) {
    var saved = readQueue(name)

    try {
      localStorage.removeItem(name)
    } catch (error) {}

    if (saved && saved.data && state.core) {
      state.core.adopt(saved.data)
    }
  }

  // Queues of closed tabs. A tab's Web Lock is free only when the tab is gone; without Web Locks a queue
  // untouched for 10 minutes counts as abandoned
  function adoptOrphans() {
    var names = []

    try {
      for (var i = 0; i < localStorage.length; i++) {
        var name = localStorage.key(i)

        if (name && name.indexOf(KEY_PREFIX) === 0 && name !== key) {
          names.push(name)
        }
      }
    } catch (error) {
      return
    }

    names.forEach(function (name) {
      if (navigator.locks && navigator.locks.request) {
        navigator.locks.request(name, { ifAvailable: true }, function (lock) {
          if (lock) {
            adopt(name)
          }
        })
        return
      }

      var saved = readQueue(name)

      if (saved && Date.now() - saved.time > ORPHAN_AGE) {
        adopt(name)
      }
    })
  }

  function oneLine(value) {
    return String(value || '').replace(/[\r\n]/g, '')
  }

  document.addEventListener('visibilitychange', function () {
    if (document.visibilityState === 'hidden') {
      onHide()
    }
  })

  window.addEventListener('pagehide', onHide)

  window.spymagic = {
    CONSENT_PENDING: CONSENT_PENDING,
    CONSENT_GRANTED: CONSENT_GRANTED,
    CONSENT_DENIED: CONSENT_DENIED,

    // Call it on the page before the engine to count visits that never reach the game: sends init at once
    start: function (options) {
      options = options || {}

      if (state.core || state.uuid) {
        return false
      }

      var uuid = String(options.uuid || '')
      var platform = options.platform === undefined ? 0 : options.platform
      var user_id = options.user_id === undefined ? 0 : options.user_id

      if (!UUID.test(uuid)) {
        warn('uuid must be an RFC 4122 uuid of version 1-5')
        return false
      }

      if (!isInteger(platform, 0, 127) || !isInteger(user_id, 0, MAX_USER_ID)) {
        warn('platform must be an integer 0-127, user_id an integer 0 to 2^53')
        return false
      }

      if (options.cookies !== undefined) {
        state.cookies = !!options.cookies
        state.cookies_set = true
      }

      if (options.consent !== undefined && !setConsent(options.consent)) {
        return false
      }

      state.uuid = uuid.toLowerCase()
      state.platform = platform
      state.user_id = user_id

      for (var i = 0; i < state.events.length; i++) {
        state.events[i].platform = platform
        state.events[i].user_id = user_id
      }

      var detail = { version: state.version, inpoint: location.href, referer: document.referrer }
      var extra = options.detail || {}

      for (var name in extra) {
        if (Object.prototype.hasOwnProperty.call(extra, name)) {
          detail[name] = extra[name]
        }
      }

      state.init_sent = window.spymagic.track('init', detail, true)
      return true
    },

    track: function (name, detail, urgent) {
      var problem = checkName(name)
      var encoded = problem ? null : encodeDetail(detail)

      if (!problem && encoded.error) {
        problem = encoded.error + ': ' + name
      }

      if (problem) {
        warn(problem)
        return false
      }

      if (state.core) {
        state.core.track(name, encoded.json, !!urgent)
        return true
      }

      return bufferTrack(name, encoded.json, !!urgent)
    },

    set_consent: setConsent,

    // Below: for the native core only (lib/web/library_spymagic.js)

    _attach: function (core) {
      var already = state.core !== null
      state.core = core

      var lines = [
        state.next_sid,
        state.init_sent ? 1 : 0,
        state.consent_set ? state.consent : -1,
        state.cookies_set ? (state.cookies ? 1 : 0) : -1,
        oneLine(location.href),
        oneLine(document.referrer),
      ]
      var handover = lines.join('\n') + '\n'

      if (!already && state.events.length > 0) {
        handover += serialize(state.events, deliveredInFlight())
      }

      state.events = []
      state.drain = 0
      state.in_flight = 0

      if (!already) {
        setTimeout(adoptOrphans, 0)
      }

      return handover
    },

    _configure: function (url, token, cookies) {
      state.url = url || DEFAULT_URL
      state.token = token
      state.cookies = cookies
    },

    _send: function (id, body, keepalive) {
      post(body, keepalive, function (status) {
        if (state.core) {
          state.core.response(id, status)
        }
      })
    },

    _save: writeQueue,
    _erase: eraseQueue,
  }
})()
