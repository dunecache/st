#!/bin/bash
# Overlay arbitration smoke test (#13): palette, sidebar and workspace menu are
# mutually exclusive on both the IPC and key paths, and refused show/hide/toggle
# requests answer ERR 409 busy instead of a misleading OK. Drives st over its
# socket under Xvfb.
set -u
cd "$(dirname "$0")/.." || exit 1
ST=${ST:-./st}

command -v Xvfb    >/dev/null || { echo "SKIP: Xvfb not found"; exit 0; }
command -v python3 >/dev/null || { echo "SKIP: python3 not found"; exit 0; }

TMP=$(mktemp -d)
export XDG_RUNTIME_DIR="$TMP/rt"; mkdir -p "$XDG_RUNTIME_DIR"
DISP=:93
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

# palette owns the screen
expect("palette show",          "palette show",       "OK")
expect("repeat show is ok",     "palette show",       "OK")
expect("sidebar refuses",       "wm sidebar show",    "ERR 409")
expect("sidebar toggle refuses","wm sidebar toggle",  "ERR 409")
expect("sidebar hide refuses",  "wm sidebar hide",    "ERR 409")
expect("menu enter refuses",    "wm enter",           "ERR 409")

# sidebar owns the screen
expect("palette hide",          "palette hide",       "OK")
expect("sidebar show",          "wm sidebar show",    "OK")
expect("palette show refuses",  "palette show",       "ERR 409")
expect("palette toggle refuses","palette toggle",     "ERR 409")
expect("palette hide refuses",  "palette hide",       "ERR 409")
expect("menu enter refuses 2",  "wm enter",           "ERR 409")

# workspace menu owns the screen
expect("sidebar hide",          "wm sidebar hide",    "OK")
expect("menu enter",            "wm enter",           "OK")
expect("palette show refuses 2","palette show",       "ERR 409")
expect("sidebar show refuses 2","wm sidebar show",    "ERR 409")
expect("menu exit",             "wm exit",            "OK")

# all clear again
expect("palette show again",    "palette show",       "OK")
expect("palette toggle",        "palette toggle",     "OK")
expect("sidebar show again",    "wm sidebar show",    "OK")
expect("sidebar hide again",    "wm sidebar hide",    "OK")
expect("ping alive",            "ping",               "pong")
sys.exit(1 if fail else 0)
PY
RC=$?
if [ $RC -eq 0 ]; then echo "OVERLAY-SMOKE: OK"; else echo "OVERLAY-SMOKE: FAILED"; exit 1; fi
