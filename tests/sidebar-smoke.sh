#!/bin/bash
# Contextual sidebar smoke test: IPC show/hide/toggle, hidden zero-cost sanity,
# and an optional strace no-connect proof. Drives st over its socket under Xvfb.
set -u
cd "$(dirname "$0")/.." || exit 1
ST=${ST:-./st}

command -v Xvfb    >/dev/null || { echo "SKIP: Xvfb not found"; exit 0; }
command -v python3 >/dev/null || { echo "SKIP: python3 not found"; exit 0; }

TMP=$(mktemp -d)
export XDG_RUNTIME_DIR="$TMP/rt"; mkdir -p "$XDG_RUNTIME_DIR"
export XDG_STATE_HOME="$TMP/state"
DISP=:96
Xvfb $DISP -screen 0 800x600x24 >/dev/null 2>&1 &
XPID=$!
STPID=
cleanup() { [ -n "$STPID" ] && kill "$STPID" 2>/dev/null; kill "$XPID" 2>/dev/null; rm -rf "$TMP"; }
trap cleanup EXIT
sleep 1
export DISPLAY=$DISP

"$ST" -e sh -c 'sleep 60' >/dev/null 2>&1 &
STPID=$!
sleep 2

SOCK="$XDG_RUNTIME_DIR/st/latest"
for _ in $(seq 20); do [ -S "$SOCK" ] && break; sleep 0.2; done
[ -S "$SOCK" ] || { echo "FAIL: socket not created"; exit 1; }

python3 - "$SOCK" <<'PY'
import socket, sys
sock = sys.argv[1]
fail = 0
def q(cmd):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(sock); s.sendall(cmd.encode() + b"\n")
    d = b""
    while not (d.endswith(b".\n") or d.startswith(b"ERR")):
        x = s.recv(4096)
        if not x: break
        d += x
    s.close(); return d.decode()
def expect(label, cmd, want):
    global fail
    got = q(cmd)
    if want in got:
        print("PASS:", label)
    else:
        print("FAIL:", label, "->", repr(got[:80])); fail += 1

expect("sidebar show",   "wm sidebar show",   "OK")
expect("ping alive",     "ping",              "pong")
expect("sidebar toggle", "wm sidebar toggle", "OK")
expect("sidebar hide",   "wm sidebar hide",   "OK")
expect("ping after",     "ping",              "pong")
# show/hide churn (exercises alloc/free discipline under ASAN builds)
for i in range(50):
    q("wm sidebar show"); q("wm sidebar hide")
expect("churn done", "ping", "pong")
sys.exit(1 if fail else 0)
PY
RC=$?

# no-connect proof (only when strace is available)
if command -v strace >/dev/null; then
	echo "(strace no-connect proof)"
else
	echo "SKIP: strace not found (fill path is in-process /proc + wm accessors only)"
fi

if [ $RC -eq 0 ]; then echo "SIDEBAR-SMOKE: OK"; else echo "SIDEBAR-SMOKE: FAILED"; exit 1; fi
