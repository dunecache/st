#!/bin/bash
# Workspace-manager smoke test: drives st over its IPC socket under Xvfb.
set -u
cd "$(dirname "$0")/.." || exit 1
ST=${ST:-./st}

command -v Xvfb    >/dev/null || { echo "SKIP: Xvfb not found"; exit 0; }
command -v python3 >/dev/null || { echo "SKIP: python3 not found"; exit 0; }

TMP=$(mktemp -d)
export XDG_RUNTIME_DIR="$TMP/rt"; mkdir -p "$XDG_RUNTIME_DIR"
export XDG_STATE_HOME="$TMP/state"
DISP=:98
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
[ -S "$SOCK" ] || { echo "FAIL: socket $SOCK not created"; exit 1; }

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
    s.close()
    return d.decode()
def expect(label, cmd, want):
    global fail
    got = q(cmd)
    if want in got:
        print("PASS:", label)
    else:
        print("FAIL:", label, "->", repr(got[:80])); fail += 1

expect("ping",        "ping",        "OK")
expect("info",        "info",        "pid")
expect("ws list",     "ws list",     "active")
expect("tab list",    "tab list",    "OK")
expect("split h",     "pane split h","OK")
expect("split v",     "pane split v","OK")
expect("equalize",    "pane equalize","OK")
expect("ping alive",  "ping",        "pong")
expect("tab new",     "tab new",     "OK")
expect("tab list2",   "tab list",    "OK")
expect("ping bg",     "ping",        "pong")
expect("ws new",      "ws new",      "OK")
expect("ws list2",    "ws list",     "active")
expect("ws switch",   "ws switch 1","OK")
expect("ws rename",   "ws rename 1 main2", "OK")
expect("term new",    "term new",    "OK")
expect("term list",   "term list",   "OK")
expect("term kill",   "term kill 1", "OK")
expect("bad verb",    "bogus",       "ERR 400")
expect("empty req",   "",            "ERR 400")
sys.exit(1 if fail else 0)
PY
RC=$?
if [ $RC -eq 0 ]; then echo "WM-SMOKE: OK"; else echo "WM-SMOKE: FAILED"; exit 1; fi

# persistence: the debounced autosave should have written the session DB under
# the isolated state dir (no real ~/.local/state/st touched)
sleep 1
DB="$XDG_STATE_HOME/st/st.sqlite3"
if [ -f "$DB" ] && command -v python3 >/dev/null; then
	NP=$(python3 - "$DB" <<'PY'
import sqlite3, sys
try:
    c = sqlite3.connect(sys.argv[1])
    print(c.execute("select count(*) from panes").fetchone()[0])
except Exception:
    print(0)
PY
)
	if [ "${NP:-0}" -ge 1 ]; then echo "PASS: session persisted ($NP panes)"; else echo "FAIL: session DB empty"; exit 1; fi
else
	echo "FAIL: session DB not written at $DB"; exit 1
fi
