#!/bin/bash
# Palette rename smoke test (#16): pick a workspace/tab in the palette, type a
# new name in the edit substate and confirm Enter commits it through the
# workspace manager. Drives st over IPC (open palette) and XTEST keystrokes
# (xdotool), then verifies the live names over IPC again.
set -u
cd "$(dirname "$0")/.." || exit 1
ST=${ST:-./st}

command -v Xvfb    >/dev/null || { echo "SKIP: Xvfb not found"; exit 0; }
command -v python3 >/dev/null || { echo "SKIP: python3 not found"; exit 0; }
command -v xdotool >/dev/null || { echo "SKIP: xdotool not found"; exit 0; }

TMP=$(mktemp -d)
export XDG_RUNTIME_DIR="$TMP/rt"; mkdir -p "$XDG_RUNTIME_DIR"
DISP=:92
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

WIN=""
for _ in $(seq 30); do
	WIN=$(xdotool search --onlyvisible --class St 2>/dev/null | head -n1)
	[ -n "$WIN" ] && break
	sleep 0.2
done
[ -n "$WIN" ] || { echo "FAIL: st window not found"; exit 1; }

python3 - "$SOCK" "$WIN" <<'PY'
import socket, subprocess, sys, time

sock, win = sys.argv[1], sys.argv[2]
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

def focus():
    subprocess.run(["xdotool", "windowfocus", "--sync", win], check=False)
    time.sleep(0.15)

def typ(text):
    focus()
    subprocess.run(["xdotool", "type", "--delay", "25", text], check=False)
    time.sleep(0.25)

def key(name):
    focus()
    subprocess.run(["xdotool", "key", "--clearmodifiers", name], check=False)
    time.sleep(0.25)

def expect(label, cmd, want, reject=None):
    global fail
    got = q(cmd)
    if want in got and (reject is None or reject not in got):
        print("PASS:", label)
    else:
        print("FAIL:", label, "->", repr(got[:120])); fail += 1

def rename(open_cmd, pick_query, newname, verify_cmd, label):
    got = q(open_cmd)
    if "OK" not in got:
        print("FAIL:", label, "palette show ->", repr(got[:80])); fail += 1
        return
    typ(pick_query)     # filter to the rename action
    key("Return")       # run it -> pick substate
    key("Return")       # pick the only candidate -> edit substate
    typ(newname)        # type the new name
    key("Return")       # commit
    time.sleep(0.3)
    expect(label, verify_cmd, newname)

rename("palette show", "rename tab", "rtabwin", "tab list", "rename tab commits")
rename("palette show", "rename workspace", "rwsnew", "ws list", "rename workspace commits")

# Escape must back out without applying anything.
q("palette show")
typ("rename tab")
key("Return")            # pick
key("Return")            # edit
typ("shouldnotapply")
key("Escape")            # edit -> pick
key("Escape")            # pick -> list
key("Escape")            # list -> close
time.sleep(0.3)
expect("escape cancels rename", "tab list", "rtabwin", reject="shouldnotapply")

sys.exit(1 if fail else 0)
PY
RC=$?

if [ $RC -eq 0 ]; then echo "PALETTE-RENAME-SMOKE: OK"; else echo "PALETTE-RENAME-SMOKE: FAILED"; exit 1; fi
