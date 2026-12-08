// Bridge from the native core (src/web.cpp) to the page script window.spymagic
// (res/web/spymagic/spymagic.js). Everything web lives in the page script; this only moves strings.
var LibrarySpyMagic = {
  $SpyMagicBridge: {
    page: function () {
      return typeof window !== 'undefined' ? window.spymagic : undefined
    },
    string: function (value) {
      var size = lengthBytesUTF8(value) + 1
      var pointer = _malloc(size)
      stringToUTF8(value, pointer, size)
      return pointer
    },
  },

  SpyMagic_JS_Attach__deps: ['$SpyMagicBridge', 'malloc', 'free', '$lengthBytesUTF8', '$stringToUTF8'],
  SpyMagic_JS_Attach: function (on_response, on_hide, on_track, on_consent, on_adopt) {
    var page = SpyMagicBridge.page()

    if (!page || !page._attach) {
      console.error('SpyMagic: spymagic.js is not on the page, check the merged engine template')
      return 0
    }

    var state = page._attach({
      response: function (id, status) {
        {{{ makeDynCall('vii', 'on_response') }}}(id, status)
      },
      hide: function () {
        {{{ makeDynCall('v', 'on_hide') }}}()
      },
      track: function (name, detail, urgent) {
        var name_pointer = SpyMagicBridge.string(name)
        var detail_pointer = detail === null ? 0 : SpyMagicBridge.string(detail)

        try {
          {{{ makeDynCall('viii', 'on_track') }}}(name_pointer, detail_pointer, urgent ? 1 : 0)
        } finally {
          _free(name_pointer)

          if (detail_pointer) {
            _free(detail_pointer)
          }
        }
      },
      consent: function (consent) {
        {{{ makeDynCall('vi', 'on_consent') }}}(consent)
      },
      adopt: function (queue) {
        var pointer = SpyMagicBridge.string(queue)

        try {
          {{{ makeDynCall('vi', 'on_adopt') }}}(pointer)
        } finally {
          _free(pointer)
        }
      },
    })

    return SpyMagicBridge.string(state)
  },

  SpyMagic_JS_Configure__deps: ['$SpyMagicBridge', '$UTF8ToString'],
  SpyMagic_JS_Configure: function (url, token, cookies) {
    var page = SpyMagicBridge.page()

    if (page && page._configure) {
      page._configure(UTF8ToString(url), UTF8ToString(token), cookies !== 0)
    }
  },

  SpyMagic_JS_Send__deps: ['$SpyMagicBridge', '$UTF8ToString'],
  SpyMagic_JS_Send: function (id, body, keepalive) {
    var page = SpyMagicBridge.page()

    if (page && page._send) {
      page._send(id, UTF8ToString(body), keepalive !== 0)
    }
  },

  SpyMagic_JS_Save__deps: ['$SpyMagicBridge', '$UTF8ToString'],
  SpyMagic_JS_Save: function (data) {
    var page = SpyMagicBridge.page()
    return page && page._save && page._save(UTF8ToString(data)) ? 1 : 0
  },

  SpyMagic_JS_Erase__deps: ['$SpyMagicBridge'],
  SpyMagic_JS_Erase: function () {
    var page = SpyMagicBridge.page()

    if (page && page._erase) {
      page._erase()
    }
  },
}

mergeInto(LibraryManager.library, LibrarySpyMagic)
