<p align="center">
  <img alt="SpyMagic for Defold" src=".github/media/banner.png" width="100%">
</p>

<p align="center">
  <a href="https://github.com/maningame/defold-spymagic/releases"><img alt="Release" src="https://img.shields.io/github/v/release/maningame/defold-spymagic?style=flat-square&label=release&color=FFD100"></a>
  <img alt="Defold 1.14.1+" src="https://img.shields.io/badge/Defold-1.14.1%2B-111314?style=flat-square">
  <img alt="Android, iOS, HTML5, macOS, Windows, Linux" src="https://img.shields.io/badge/platform-Android%20%7C%20iOS%20%7C%20HTML5%20%7C%20macOS%20%7C%20Windows%20%7C%20Linux-111314?style=flat-square">
  <img alt="MIT" src="https://img.shields.io/badge/license-MIT-111314?style=flat-square">
</p>

<p align="center"><b>English</b> · <a href="README.ru.md">Русский</a></p>

[SpyMagic](https://spymagic.pro) analytics for Defold. Events wait in a queue saved on disk and leave in batches from
the extension itself, not from a script: unloading a scene, killing the app or closing the browser tab loses nothing,
and a batch that failed goes again later.

| | |
|---|---|
| Server | SpyMagic `track/`, format 1 |
| Defold | 1.14.1 and newer |
| Platforms | Android, iOS, HTML5, macOS, Windows, Linux |
| Requires | nothing |

## Install

Add to `game.project` → **Project → Dependencies**, then **Project → Fetch Libraries**:

```ini
https://github.com/maningame/defold-spymagic/archive/refs/tags/1.0.2.zip
```

## Quick start

```lua
-- In a script that lives the whole session, e.g. the bootstrap
spymagic.init({ uuid = device_uuid, platform = 16 })

spymagic.track("level_up", { level = 5 })
spymagic.register(user_id, { name = name }) -- a new player, sent at once
spymagic.auth(user_id)                      -- a returning one, sent at once
```

`device_uuid` is your install id, an RFC 4122 uuid of version 1–5: the server silently drops anything else, so
`init` refuses it.

## Setup

`game.project`, section `[spymagic]` (SpyMagic in the editor):

| Key | Default | |
|---|---|---|
| `token` | | Mig-Token of the game from the SpyMagic project settings. Required |
| `url` | `https://spymagic.pro/track/` | |
| `cookies` | `1` | HTML5: send cookies. The `mig_uid` cookie links one player across games; turn it off on sites that ask for consent |

On HTML5 the extension adds its page script to the engine template by itself. To count visits that never reach the
game, start SpyMagic on the page before the engine: `init` goes at once, and page events wait in the same queue as the
game's.

```html
<script>
  spymagic.start({ uuid: my_uuid, platform: 16 })
  spymagic.track("page_open", { from: location.search })
</script>
```

The game then passes the same uuid to `spymagic.init`, which does not send `init` again. A consent dialog on the page
calls `spymagic.set_consent(spymagic.CONSENT_DENIED)` right there.

## API

| Function | What it does |
|---|---|
| `spymagic.init(options)` | Starts and sends `init`. `uuid` (required), `platform` 0–127, `user_id`, `consent`, `detail` (extra init fields), `send_init`, `cookies`, `storage` (queue file), `url`, `token` |
| `spymagic.track(event, [detail], [urgent])` | Queues an event; `urgent` sends everything queued now |
| `spymagic.register(user_id, [detail])` | A new player: creates the profile on the server, sent at once |
| `spymagic.auth(user_id, [detail])` | A returning player, sent at once |
| `spymagic.set_user(user_id)` | User id of the following events, 0 after logout |
| `spymagic.set_platform(platform)` | Platform id of the following events |
| `spymagic.set_consent(consent)` | `CONSENT_GRANTED` (default), `CONSENT_PENDING` (memory only) or `CONSENT_DENIED` (queue erased) |
| `spymagic.set_enabled(enabled)` | The game's own switch: test builds, a flag from your server |
| `spymagic.flush()` | Sends everything now, e.g. before `sys.reboot` |
| `spymagic.set_listener(listener)` | `function(self, kind, info)` for problems worth logging |
| `spymagic.get_stats()` | `started`, `queued`, `in_flight`, `sent`, `dropped`, `failures`, `retry_in`, `last_status` |

- Calls never raise errors: they return `false` and the reason.
- Editor hints: `spymagic/api/spymagic.script_api`. Every call on one screen: `example/`.

## How it works

- **Checked before the queue.** Event names, the detail size and UTF-8, the uuid: everything the server would drop
  silently or together with the whole batch. The detail is encoded to JSON at once, so changing the table later
  changes nothing.
- **Batches.** Up to 30 events and 60 KB, one request at a time. A batch goes when it is full, after 30 s, when the
  app goes to the background or the tab is hidden, and at once for urgent events.
- **Retries.** No network, timeouts and 503 are retried after 5 s, doubling up to 5 min. Other 5xx get 5 attempts,
  then the batch is dropped and reported; 4xx are dropped and reported; 401 stops sending until the next launch.
- **Disk.** Android, iOS and desktop keep the queue in a file next to the game saves, HTML5 in `localStorage`, one key
  per tab. A tab closed offline leaves its queue to the next one.
- **Requests.** Native platforms send from a thread of their own over the engine TLS sockets; HTML5 uses `fetch` with
  `keepalive`, which outlives a closed tab.

The full rules and the server protocol: [SPEC.md](SPEC.md).

```lua
spymagic.set_listener(function(self, kind, info)
  -- invalid_event, queue_overflow, rejected, server_error, unauthorized, storage_error
  print("spymagic", kind, info.count, info.message)
end)
```

A kind is reported on its 1st, 10th, 100th… occurrence in a launch.

## Tests

- `test/host.sh` builds the core and the whole extension on Linux with the engine and the network replaced by mocks
  (`test/host_sdk.h`; the JSON encoder is `lua_cjson.c` of Defold 1.14.1, the engine's own until 1.14.2 replaced it
  with an encoder that refuses the same values) and runs 208 checks of
  the core and 164 of the Lua API on Lua 5.1 and LuaJIT, then both again under ASan and UBSan, and the Lua API once
  more on the extension declaration and app events of Defold 1.14.1.
- `test/e2e.sh` adds the page script in node (46 checks) and runs the example against a stand-in server
  (`tools/mock_server.js`) on headless Linux and in headless Chromium (33 checks): the queue while offline, closed
  tabs, no duplicates. Checked on Defold 1.14.1 and 1.14.2 on Linux and in HTML5; Android, iOS and Windows builds
  compile.

## License

MIT © Maningame. Made by [Maningame](https://github.com/maningame).

<sub>Android robot in the banner is reproduced from work created and shared by Google, CC BY 3.0. HTML5 logo in the banner by W3C, CC BY 3.0.</sub>
