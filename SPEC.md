# SpyMagic SDK: behaviour and protocol

This is the contract for the native core (`spymagic/src/core.cpp`) and the page script
(`spymagic/res/web/spymagic/spymagic.js`). Both follow it, and the tests check it. The server behaviour below
was taken from the SpyMagic server code on 2026-12-08 and checked against the live server.

## Protocol

One endpoint, `POST <url>` (default `https://spymagic.pro/track/`).

```
Content-Type: application/json
Mig-Token: <game token>

{"format":1,"uuid":"<uuid>","user_id":<int>,"platform":<int>,"events":[
  {"sid":<int>,"event":"<name>","detail":{...},"time":<unix seconds>}, ...]}
```

- The token is `<game id>.<signature>`, one per game, header only. Without the header the answer
  is 401, so `navigator.sendBeacon` and header-less requests are not possible.
- `user_id` and `platform` apply to the whole request. The SDK groups events so that one request carries
  events with the same `user_id` and `platform`.
- `time` is client time in seconds; the column is `int(11)`, milliseconds would break the insert.
  For `init`, `register` and `auth` the server stores its own time.
- No compression: the server does not decode `Content-Encoding`.
- Extra fields in an event are ignored; the server reads `event`, `detail`, `sid`, `time`.

### Answers

| Status | Meaning | SDK |
|---|---|---|
| 2xx (204 normally) | accepted | remove the batch |
| 0, 408, 429, 503 | no answer, timeout, overload, database down: nothing written | retry the same batch with backoff, no attempt limit |
| other 5xx | exception on the server, part of the batch may be written | retry, at most 5 attempts per batch, then drop and report |
| 401, 403 | wrong token or deleted project | report once, stop sending until the next launch, keep the queue |
| 400 and other 4xx, 3xx | rejected; events before the bad one are already written (the server stops mid-batch) | drop the batch and report |

Backoff after a failed request: 5 s, doubling, at most 300 s. Any success resets it.

### What the server accepts silently (and the SDK must prevent)

- A uuid that is not RFC 4122 version 1–5 with variant 8, 9, a or b: answer 204, nothing
  written. The SDK refuses such a uuid in `init`.
- An empty or blank event name: skipped or 400 for the rest of the batch.
- Invalid UTF-8 anywhere in the body: `json_decode` fails, the whole request becomes 400.
- `register` or `auth` without a user id: 400 and the rest of the batch is lost.
- A detail longer than the `text` column (65 535 bytes).

### Special events

- `init` — once per launch. Creates the device record (`users_uuid`: platform, `inpoint`, `referer`, `version`)
  and on the web sets the `mig_uid` cookie that links one player across our games. The server keeps the platform of
  the first `init` of a device. The SDK sends it itself; a game that learns its platform later starts with
  `send_init = false` and tracks `init` when it knows.
- `register` — creates the player profile; needs a user id. Sent at once.
- `auth` — login. The server does not create a profile from it; its cron does, and only from
  `detail.user_id`. The SDK puts the user id both into the request and into `detail.user_id`. Sent at once.

## Validation

Done before an event enters the queue. A rejected event is dropped alone and reported; the call returns
`false` and the reason.

| Field | Rule |
|---|---|
| uuid | `^[0-9a-f]{8}-[0-9a-f]{4}-[1-5][0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$`, case-insensitive; sent as the game gave it, the server keys devices by this string |
| event name | 1–100 bytes of valid UTF-8, no control characters, no leading or trailing spaces |
| detail | absent or a table; encoded to JSON at once; valid UTF-8; at most 32 768 bytes |
| platform | integer 0–127 (`users_uuid.platform` is `tinyint`) |
| user id | integer, 0 to 2^53; `register` and `auth` need it above 0 |

The detail is encoded when `track` is called, so changing the table afterwards does not change the event.
On the native side encoding goes through the engine JSON encoder in protected mode: NaN, infinity, sparse
arrays and cycles make it fail, and that fails only this event.

## Queue

- Each event is stored as ready JSON with its `user_id` and `platform`.
- At most 500 events or 1 MB. On overflow the oldest events are dropped and the loss is reported.
- A batch takes events from the head while `user_id` and `platform` stay the same: at most 30 events and
  60 000 bytes of body (keepalive requests in a browser may carry 64 KiB in total).
- One request in flight. A request with no answer for 60 s counts as status 0; a late answer to it is
  ignored.

### When a batch goes

- an urgent event (`register`, `auth`, `init`, or `track` with `urgent`) or `flush()`: everything queued at
  that moment is sent, batch after batch;
- a full batch (30 events) in the queue;
- the oldest event waited 30 s;
- the app goes to the background or the page is hidden.

Nothing goes while the SDK is not started, disabled, without consent, after a 401, or during backoff.

### Sequence and time

`sid` counts events of one launch from 1. On the web the page and the engine share one counter. `time` is
the device clock in whole seconds when `track` was called.

## Consent and switches

| State | Collect | Send | Disk |
|---|---|---|---|
| granted (default) | yes | yes | yes |
| pending | in memory | no | no; the queue saved earlier stays and is loaded into memory |
| denied | no | no | the queue and its file are erased |

`set_enabled(false)` is the game's own switch (test builds, a flag from the game server). While it is off
new events are dropped and nothing is sent; the queue stays.

## Storage

- Native: one file next to the game saves, rewritten when the queue changed, at most every 2 s, and at once
  when the app goes to the background. Writing goes to `<file>.tmp` and is then renamed, so a write cut off
  midway never leaves a broken file.
- Web: `localStorage`, key `spymagic:<tab>`; every page load is a tab of its own.
- Format, both: first line `spymagic 1 <inflight>`, then one line per event `<user_id> <platform> <json>`.
  The JSON never has a raw line break. Unknown versions and broken lines are skipped.

### Closing a page

- Every web request is sent with `keepalive`, so a request in flight survives the tab being closed.
- When the page is hidden (`visibilitychange` to hidden, `pagehide`) the core sends the next batch if nothing
  is in flight, and saves the queue at once.
- `inflight` in the saved queue is the number of head events in a keepalive request. They count as delivered:
  the next load skips them. If the page lives on, the answer decides as usual. While sending fails (the last
  answer was an error) the mark is 0: such a request most likely fails too, and the next load sends the
  events again.
- Queues of closed tabs are picked up by the next page: it takes the tab's Web Lock
  (`navigator.locks`), which is free only when that tab is gone. Without Web Locks, queues untouched for
  10 minutes are taken.

### Before the engine starts (web)

The page script loads in `<head>`, before the engine. The game page may call `spymagic.start({ uuid,
platform })`: it sends `init` at once, and later `spymagic.track` calls wait in memory. If the tab is hidden
before the engine starts they are sent with keepalive. When the engine starts the core takes over what is
left, together with the `sid` counter, and the page calls go to the core from then on.

## Reports

The game listener gets `(kind, info)`. A kind is reported on its 1st, 10th, 100th, 1000th… occurrence in a
launch, `info.count` is the total so far.

| Kind | When |
|---|---|
| `invalid_event` | an event failed validation |
| `queue_overflow` | old events dropped to keep the limit |
| `rejected` | a batch dropped after 400 or another 4xx |
| `server_error` | a batch dropped after 5 failed attempts with 5xx |
| `unauthorized` | 401 or 403, sending stopped until the next launch |
| `storage_error` | the queue file could not be read or written |
