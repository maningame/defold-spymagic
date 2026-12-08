#!/usr/bin/env bash
# Live check against the real SpyMagic server, with the token of a test project. It writes to the server, so it
# is not part of e2e.sh. The token comes from SPYMAGIC_TOKEN or ~/.config/spymagic/test-token and is never
# printed or committed.
#
#   test/live.sh
#
# Linux: the example sends; then runs with the server out of reach and keeps its queue on disk; then sends it.
# Web: the example bundle in headless Chromium, page events before the engine, the tab closing.
# Prints the device uuids: look them up in the project's events to see what arrived.

set -eo pipefail

cd "$(dirname "$0")/.."

WORK=${WORK:-/var/tmp/spymagic-live}
BOB=${BOB:-$HOME/.cache/defold-cli/bob/1.14.1/bob.jar}
BUILD_SERVER=${BUILD_SERVER:-https://build.defold.com}
URL=${SPYMAGIC_URL:-https://spymagic.pro/track/}
TOKEN=${SPYMAGIC_TOKEN:-$(cat "$HOME/.config/spymagic/test-token" 2>/dev/null || true)}

if [ -z "$TOKEN" ]; then
  echo "no token: set SPYMAGIC_TOKEN or put it into ~/.config/spymagic/test-token"
  exit 1
fi

mkdir -p "$WORK"
chmod 700 "$WORK"
trap 'rm -f "$WORK/live.settings"; rm -rf build' EXIT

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

new_uuid() {
  python3 -c 'import uuid; print(uuid.uuid4())'
}

# PARTS="linux" or "web" runs one of them
PARTS=" ${PARTS:-linux web} "

if [[ $PARTS == *" linux "* ]]; then
echo "== headless Linux"
bundle x86_64-linux "$WORK/linux" --variant headless
ENGINE=$(ls "$WORK"/linux/*/*.x86_64)
HOME_DIR="$WORK/home"
LINUX_UUID=$(new_uuid)
# Its own player: each register rebinds the profile, so the two devices must not share one
LINUX_USER=${LINUX_USER:-1002}
rm -rf "$HOME_DIR"
mkdir -p "$HOME_DIR"

run() { # run <url> <step>
  (cd "$(dirname "$ENGINE")" && HOME="$HOME_DIR" timeout 60 "$ENGINE" --config=spymagic.url="$1" \
    --config=spymagic.token="$TOKEN" --config=test.uuid="$LINUX_UUID" --config=test.user_id="$LINUX_USER" \
    --config=test.e2e="$2" 2>&1 | grep "E2E")
}

run "$URL" send
# Nothing listens on port 9: the batch fails and the queue is on disk when the example quits
run "https://127.0.0.1:9/track/" offline
run "$URL" resend
echo "linux uuid $LINUX_UUID, user $LINUX_USER: 15 events (init, example_open, level_up, register, purchase per step send, offline, resend)"
fi

if [[ $PARTS == *" web "* ]]; then
echo "== web"
WEB_UUID=$(new_uuid)
cat > "$WORK/live.settings" << EOF
[spymagic]
url = $URL
token = $TOKEN

[test]
e2e = web
uuid = $WEB_UUID
EOF
bundle wasm-web "$WORK/web" --settings "$WORK/live.settings"
rm -f "$WORK/live.settings"
BUNDLE=$(ls -d "$WORK"/web/*/ | head -1) UUID="$WEB_UUID" URL="$URL" node test/web/live.js
echo "web uuid $WEB_UUID, user 1001: 7 events (init and page_open from the page, example_open, level_up, register, purchase, after_attach)"
fi

# The bundles and the build cache carry the token in game.projectc and the page
rm -rf "$WORK/linux" "$WORK/web" "$WORK/home" build

