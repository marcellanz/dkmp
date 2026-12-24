#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Serve web/ on a local port, run the headless-browser checks against it
# (the page, the guided use cases and the theses, all at the same time), and
# stop the server again. Takes about two and a half minutes.
#
#   web-check.sh [port]
#
# Needs chromium and the Node.js module puppeteer-core (NODE_PATH).
V2=$(cd "$(dirname "$0")/.." && pwd)
PORT=${1:-8081}
NODE_PATH=${NODE_PATH:-/home/agent/tools/node_modules}
export NODE_PATH

python3 -m http.server "$PORT" --bind 127.0.0.1 -d "$V2/web" >/dev/null 2>&1 &
server=$!
trap 'kill $server 2>/dev/null' EXIT
sleep 1
out=$(mktemp -d)
trap 'kill $server 2>/dev/null; rm -rf "$out"' EXIT

node "$V2/web/test/scenarios-check.cjs" "http://localhost:$PORT/" "$out" >"$out/log" 2>&1 &
scenarios=$!
failed=0
node "$V2/web/test/browser-check.cjs" "http://localhost:$PORT/" "$V2/web/screenshot.png" || failed=1
wait $scenarios || failed=1
cat "$out/log"
exit $failed
