#!/bin/bash
# Input-freeze regression test: after the child produces tty output and
# then goes silent (prompt drawn, raw TUI idle), st must still accept
# typed input. Guards against the active pane being read twice per
# event-loop wakeup (run() + wmfdread()), which blocked the loop in the
# second read() until further output arrived.
set -u
cd "$(dirname "$0")/.." || exit 1
ST=${ST:-./st}

command -v Xvfb    >/dev/null || { echo "SKIP: Xvfb not found";    exit 0; }
command -v python3 >/dev/null || { echo "SKIP: python3 not found"; exit 0; }
command -v xdotool >/dev/null || { echo "SKIP: xdotool not found"; exit 0; }

TMP=$(mktemp -d)
RECV="$TMP/recv"; READY="$TMP/ready"
DISP=:97
Xvfb $DISP -screen 0 800x600x24 >/dev/null 2>&1 &
XPID=$!
STPID=
cleanup() { [ -n "$STPID" ] && kill "$STPID" 2>/dev/null; kill "$XPID" 2>/dev/null; rm -rf "$TMP"; }
trap cleanup EXIT
sleep 1
export DISPLAY=$DISP
export RECV READY

cat >"$TMP/child.py" <<'PY'
import os, tty
try: tty.setraw(0)
except Exception: pass
log = open(os.environ["RECV"], "ab", buffering=0)
open(os.environ["READY"], "w").close()
os.write(1, b"READY\n")          # one output burst, then silence
while True:
    try: d = os.read(0, 1024)
    except OSError: break
    if not d: break
    log.write(d)
PY

timeout 20 "$ST" -e python3 "$TMP/child.py" >/dev/null 2>&1 &
STPID=$!

# wait for the child's output burst, then give st time to drain it
for _ in $(seq 1 100); do [ -f "$READY" ] && break; sleep 0.1; done
[ -f "$READY" ] || { echo "FAIL: child never started"; exit 1; }
sleep 1

WID=""
for _ in $(seq 1 50); do
    WID=$(xdotool search --name python3 2>/dev/null | head -1)
    [ -n "$WID" ] && break
    sleep 0.1
done
[ -n "$WID" ] || { echo "FAIL: st window not found"; exit 1; }
xdotool windowfocus "$WID" 2>/dev/null

xdotool type --delay 5 "AFTER_OUTPUT_OK" 2>/dev/null

for _ in $(seq 1 30); do
    grep -q "AFTER_OUTPUT_OK" "$RECV" 2>/dev/null && break
    sleep 0.1
done

if grep -q "AFTER_OUTPUT_OK" "$RECV" 2>/dev/null; then
    echo "PASS: input accepted after child output burst"
    echo "INPUT-SMOKE: OK"
else
    echo "FAIL: input lost after child output burst (recv: $(cat "$RECV" 2>/dev/null | tr -d '\r\n'))"
    echo "INPUT-SMOKE: FAILED"
    exit 1
fi
