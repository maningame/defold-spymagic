#!/usr/bin/env bash
# Everything that runs without a device: host tests of the core, the page script in node, and the example
# end to end against tools/mock_server.js, on headless Linux and in headless Chromium. Builds go through
# the Defold build server.
#
#   test/e2e.sh
#
# Needs java, node, curl and `npm install` in the repository (playwright-core). BOB is bob.jar 1.14.1,
# CHROME a chrome-headless-shell (default: the newest in ~/.cache/ms-playwright). Temporary files go to WORK.

set -eo pipefail

cd "$(dirname "$0")/.."

WORK=${WORK:-/var/tmp/spymagic-test}
BOB=${BOB:-$HOME/.cache/defold-cli/bob/1.14.1/bob.jar}
BUILD_SERVER=${BUILD_SERVER:-https://build.defold.com}
mkdir -p "$WORK"

bundle() { # bundle <platform> <output> [bob options]
  local platform=$1 output=$2
  shift 2
  rm -rf "$output"

  if ! java -jar "$BOB" --platform "$platform" --archive --build-server "$BUILD_SERVER" --bundle-output "$output" "$@" \
    resolve build bundle > "$output.log" 2>&1; then
    grep -v '^ *[0-9]*% ' "$output.log" | tail -30
    exit 1
  fi
}

test/host.sh

echo "== page script"
node test/web/page_test.js | tail -1

echo "== headless Linux"
bundle x86_64-linux "$WORK/linux" --variant headless
ENGINE=$(ls "$WORK"/linux/*/*.x86_64)
HOME_DIR="$WORK/home"
LOG="$WORK/linux.jsonl"
rm -rf "$HOME_DIR"
mkdir -p "$HOME_DIR"
: > "$LOG"

node tools/mock_server.js --port 8790 --log "$LOG" --mode ok > "$WORK/mock.log" 2>&1 &
MOCK=$!
trap 'kill $MOCK 2>/dev/null || true' EXIT
sleep 0.5

run() { # run <step>: the example exits 0 when the step passed
  (cd "$(dirname "$ENGINE")" && HOME="$HOME_DIR" timeout 60 "$ENGINE" --config=spymagic.url=http://127.0.0.1:8790/track/ \
    --config=spymagic.token=1.test --config=test.e2e="$1" 2>&1 | grep "E2E")
}

mode() {
  curl -s "http://127.0.0.1:8790/control?mode=$1" > /dev/null
}

run send
mode down
run offline
mode ok
run resend
kill $MOCK
trap - EXIT

# send, offline and resend each track the same five events once; offline ones arrive with resend
node -e '
const events = require("fs").readFileSync(process.argv[1], "utf8").split("\n").filter(Boolean)
  .flatMap((line) => JSON.parse(line).written || [])
const count = (name, step) => events.filter((e) => e.event === name && (!step || (e.detail || {}).step === step)).length
const problems = []
for (const name of ["init", "example_open", "level_up", "register", "purchase"])
  if (count(name) !== 3) problems.push(name + " " + count(name))
for (const step of ["send", "offline", "resend"])
  if (count("example_open", step) !== 1) problems.push("example_open " + step + " " + count("example_open", step))
if (count("nan") || count("bad name ")) problems.push("invalid events reached the server")
if (events.some((e) => e.event === "register" && !(e.user_id === 1001 && e.detail.user_id === 1001))) problems.push("register user id")
console.log(problems.length ? "FAIL " + problems.join(", ") : "linux: every event once, offline ones delivered later")
process.exit(problems.length ? 1 : 0)
' "$LOG"

echo "== web"
bundle wasm-web "$WORK/web" --settings test/web/e2e.settings
BUNDLE=$(ls -d "$WORK"/web/*/ | head -1) LOG="$WORK/web.jsonl" node test/web/e2e.js | grep -v "status of 503"

echo "all tests passed"
