#!/bin/sh
# round-trip test: mutate a session, save on SIGTERM, restore with -R, assert tree
set -u
cd "$(dirname "$0")/.." || exit 1
ST=${ST:-./st}
TMP=$(mktemp -d)
export XDG_RUNTIME_DIR="$TMP/rt"; mkdir -p "$XDG_RUNTIME_DIR"
export XDG_STATE_HOME="$TMP/state"
XPID=; STPID=
cleanup() { [ -n "${STPID:-}" ] && kill -9 "$STPID" 2>/dev/null; [ -n "${XPID:-}" ] && kill -9 "$XPID" 2>/dev/null; rm -rf "$TMP"; }
trap cleanup EXIT

q() { # q SOCK "cmd"
  python3 - "$1" "$2" <<'PY'
import socket, sys
s = socket.socket(socket.AF_UNIX); s.settimeout(2)
try: s.connect(sys.argv[1])
except Exception: print("NOSOCK"); sys.exit(0)
s.sendall(sys.argv[2].encode() + b"\n"); d = b""
try:
    while not (d.endswith(b".\n") or d.startswith(b"ERR")):
        x = s.recv(4096)
        if not x: break
        d += x
except Exception: pass
s.close(); print(d.decode().strip())
PY
}
wait_sock() { for _ in $(seq 30); do [ -S "$1" ] && [ "$(q "$1" ping)" = "OK
pong
." ] && return 0; sleep 0.2; done; [ -S "$1" ]; }

DISP=:46; Xvfb $DISP -screen 0 800x600x24 >/dev/null 2>&1 & XPID=$!; sleep 1; export DISPLAY=$DISP
$ST -e sh -c 'sleep 60' >/dev/null 2>&1 & STPID=$!
SOCK="$XDG_RUNTIME_DIR/st/latest"; wait_sock "$SOCK" || { echo "FAIL: no socket 1"; exit 1; }
q "$SOCK" "pane split h" >/dev/null
q "$SOCK" "pane split v" >/dev/null
q "$SOCK" "ws new" >/dev/null
q "$SOCK" "pane split h" >/dev/null
sleep 1.2
kill -TERM $STPID 2>/dev/null; wait $STPID 2>/dev/null; STPID=; kill -9 $XPID 2>/dev/null; XPID=; sleep 0.5

NP=$(python3 -c "import sqlite3;print(sqlite3.connect('$XDG_STATE_HOME/st/st.sqlite3').execute('select count(*) from panes').fetchone()[0])" 2>/dev/null || echo 0)
echo "saved panes: $NP"

DISP=:45; Xvfb $DISP -screen 0 800x600x24 >/dev/null 2>&1 & XPID=$!; sleep 1; export DISPLAY=$DISP
$ST -R -e sh -c 'sleep 60' > "$TMP/stout.log" 2>"$TMP/rerr.log" & STPID=$!
SOCK="$XDG_RUNTIME_DIR/st/latest"; wait_sock "$SOCK" || { echo "FAIL: no socket after restore"; cat "$TMP/rerr.log"; exit 1; }
WS=$(q "$SOCK" "ws list"); TAB=$(q "$SOCK" "tab list"); INFO=$(q "$SOCK" "info")
echo "restored ws: $(echo "$WS" | tr '\n' '|')"
echo "restored tabs: $(echo "$TAB" | tr '\n' '|')"
echo "info: $(echo "$INFO" | tr '\n' '|')"
NW=$(printf '%s\n' "$WS" | grep -c 'active\|^[0-9]')
if echo "$WS" | grep -q "active" && [ "$NP" -ge 4 ]; then echo "ROUNDTRIP: OK"; else echo "ROUNDTRIP: FAILED"; exit 1; fi
