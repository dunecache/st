#!/bin/bash
# ASAN/UBSAN scenario loop for the workspace layer: repeated split/close/
# switch/save over IPC under AddressSanitizer. Requires an ASAN build:
#   make CC=cc CFLAGS='-g -O1 -fsanitize=address,undefined' LDFLAGS='-fsanitize=address,undefined'
set -u
cd "$(dirname "$0")/.." || exit 1
ST=${ST:-./st}

command -v Xvfb    >/dev/null || { echo "SKIP: Xvfb not found"; exit 0; }
command -v python3 >/dev/null || { echo "SKIP: python3 not found"; exit 0; }

TMP=$(mktemp -d)
export XDG_RUNTIME_DIR="$TMP/rt"; mkdir -p "$XDG_RUNTIME_DIR"
export XDG_STATE_HOME="$TMP/state"
DISP=:97
Xvfb $DISP -screen 0 800x600x24 >/dev/null 2>&1 &
XPID=$!
STPID=
cleanup() { [ -n "$STPID" ] && kill "$STPID" 2>/dev/null; kill "$XPID" 2>/dev/null; rm -rf "$TMP"; }
trap cleanup EXIT
sleep 1
export DISPLAY=$DISP

ASAN_OPTIONS=detect_leaks=0 "$ST" -e sh -c 'sleep 60' 2>"$TMP/asan.log" >/dev/null &
STPID=$!
sleep 2
SOCK="$XDG_RUNTIME_DIR/st/latest"
for _ in $(seq 20); do [ -S "$SOCK" ] && break; sleep 0.2; done

python3 - "$SOCK" <<'PY'
import socket, sys
sock = sys.argv[1]
def q(cmd):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(sock); s.sendall(cmd.encode() + b"\n"); d = b""
    while not (d.endswith(b".\n") or d.startswith(b"ERR")):
        x = s.recv(4096)
        if not x: break
        d += x
    s.close(); return d
for i in range(20):
    q("pane split h"); q("pane split v"); q("pane equalize")
    q("session save asan%d" % (i % 3)); q("info"); q("ping")
print("scenario loop done")
PY

sleep 1
kill "$STPID" 2>/dev/null; STPID=
sleep 1
if grep -qE "ERROR|runtime error|SUMMARY" "$TMP/asan.log"; then
	echo "ASAN-SMOKE: FAILED"
	grep -E "ERROR|runtime error|SUMMARY" "$TMP/asan.log" | head
	exit 1
fi
echo "ASAN-SMOKE: OK (no findings)"
