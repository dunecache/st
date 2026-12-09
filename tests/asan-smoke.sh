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
import re, socket, sys
sock = sys.argv[1]
def q(cmd):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(sock); s.sendall(cmd.encode() + b"\n"); d = b""
    while not (d.endswith(b".\n") or d.startswith(b"ERR")):
        x = s.recv(4096)
        if not x: break
        d += x
    s.close(); return d
def nid(cmd):
    m = re.search(r"OK\n(\d+)", q(cmd).decode())
    return int(m.group(1)) if m else -1
for i in range(12):
    q("pane split h"); q("pane split v"); q("pane equalize")
    w = nid("ws new asanws%d" % i)
    t = nid("tab new asantab%d" % i)
    q("pane split h")
    q("palette show")
    q("palette exec ws.%d" % w)
    q("palette exec tab.%d.%d" % (w, t))
    q("palette hide")
    q("ws rename %d asanren%d" % (w, i))
    q("tab rename asantabren%d" % i)
    q("palette toggle"); q("palette exec pane.equalize"); q("palette toggle")
    q("wm sidebar show"); q("wm sidebar hide")
    q("ws switch %d" % w); q("tab switch %d" % t)
    q("session save asan%d" % (i % 3)); q("info"); q("ping")
    q("tab close %d" % t); q("ws close %d" % w)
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
