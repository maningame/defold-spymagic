# Changelog

## 1.0.2 — 2026-12-16

- Defold 1.14.2 no longer warns `Extension 'SpyMagic' uses deprecated FExtensionOnEvent and ExtensionEvent`: on
  1.14.2 and newer the extension is declared through a register callback and listens to the generic engine events,
  window focus lost and minimized send and save the queue as before. Defold 1.14.1 keeps the old declaration.

## 1.0.1 — 2026-12-09

- Fix: a listener that replaced or removed itself with `spymagic.set_listener` while it ran was destroyed in the
  middle of its own call, and the engine then used freed memory. The old listener now lives until its call returns.

## 1.0.0 — 2026-12-08

First release.

- `spymagic.init`, `track`, `register`, `auth`, `set_user`, `set_platform`, `set_consent`, `set_enabled`, `flush`,
  `set_listener`, `get_stats`; `CONSENT_PENDING`, `CONSENT_GRANTED`, `CONSENT_DENIED`, `VERSION`.
- Native core on every platform: a queue saved on disk, batches of up to 30 events and 60 KB, retries with backoff,
  consent, reports to a listener. Events are checked by the rules of the SpyMagic server before they are queued.
- Android, iOS and desktop send from a thread of their own over the engine TLS sockets and send and save the queue
  when the app goes to the background.
- HTML5: the page script collects events before the engine starts, sends with `keepalive` when the tab is hidden and
  hands queues of closed tabs to the next one.
- Defold 1.14.1 and newer.
