#!/bin/bash
# Palette mouse-ownership smoke test (#18): while the palette is visible the
# program under it must not receive mouse reports. Drives st over IPC under
# Xvfb and injects real pointer events with xdotool, watching what the terminal
# writes back to the foreground program.
set -u
cd "$(dirname "$0")/.." || exit 1
ST=${ST:-./st}

command -v Xvfb    >/dev/null || { echo "SKIP: Xvfb not found"; exit 0; }
command -v xdotool >/dev/null || { echo "SKIP: xdotool not found"; exit 0; }
command -v python3 >/dev/null || { echo "SKIP: python3 not found"; exit 0; }

TMP=$(mktemp -d)
export XDG_RUNTIME_DIR="$TMP/rt"; mkdir -p "$XDG_RUNTIME_DIR"
DISP=:$(( ($$ % 300) + 200 ))
Xvfb $DISP -screen 0 800x600x24 >/dev/null 2>&1 &
XPID=$!
STPID=
cleanup() { [ -n "$STPID" ] && kill "$STPID" 2>/dev/null; kill "$XPID" 2>/dev/null; rm -rf "$TMP"; }
trap cleanup EXIT
for _ in $(seq 50); do
	DISPLAY=$DISP xdotool getdisplaygeometry >/dev/null 2>&1 && break
	sleep 0.1
done
export DISPLAY=$DISP

LOG="$TMP/events"
"$ST" -e python3 tests/mouse-logger.py "$LOG" >/dev/null 2>"$TMP/st.err" &
STPID=$!
sleep 2

SOCK="$XDG_RUNTIME_DIR/st/latest"
for _ in $(seq 50); do [ -S "$SOCK" ] && break; sleep 0.2; done
[ -S "$SOCK" ] || { echo "FAIL: socket not created"; exit 1; }

python3 - "$SOCK" "$LOG" "$STPID" <<'PY'
import socket
import subprocess
import sys
import time

sock, log, stpid = sys.argv[1], sys.argv[2], int(sys.argv[3])
fail = 0


def q(cmd):
    last = None
    for _ in range(20):
        try:
            s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            s.connect(sock)
        except OSError as e:
            last = e
            time.sleep(0.1)
            continue
        s.sendall(cmd.encode() + b"\n")
        d = b""
        while not (d.endswith(b".\n") or d.startswith(b"ERR")):
            x = s.recv(4096)
            if not x:
                break
            d += x
        s.close()
        return d.decode()
    raise last


def read_events():
    try:
        return open(log, "rb").read()
    except OSError:
        return b""


def clear_events():
    open(log, "wb").close()


def xdo(*args):
    subprocess.run(["xdotool"] + [str(a) for a in args],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def wait_ready():
    for _ in range(40):
        if b"READY" in read_events():
            return True
        time.sleep(0.1)
    return False


def window():
    for _ in range(20):
        out = subprocess.run(["xdotool", "search", "--pid", str(stpid)],
                             capture_output=True, text=True).stdout.split()
        if out:
            return out[0]
        time.sleep(0.1)
    return None


if not wait_ready():
    print("FAIL: mouse logger did not become ready")
    sys.exit(1)

wid = window()
if not wid:
    print("FAIL: st window not found")
    sys.exit(1)
out = subprocess.run(["xdotool", "getwindowgeometry", "--shell", wid],
                     capture_output=True, text=True).stdout
geo = dict(line.split("=", 1) for line in out.split() if "=" in line)
gx, gy = int(geo["X"]), int(geo["Y"])
gw, gh = int(geo["WIDTH"]), int(geo["HEIGHT"])
cx, cy = gx + gw // 2, gy + gh // 2
xdo("windowfocus", "--sync", wid)
q("ping")
time.sleep(0.5)


def jiggle():
    xdo("mousemove", cx - 30, cy - 30)
    time.sleep(0.15)
    xdo("mousemove", cx + 30, cy + 30)
    time.sleep(0.2)


def motion_reported():
    for _ in range(12):
        clear_events()
        jiggle()
        ev = read_events()
        if b"\033[<" in ev or b"\033[M" in ev:
            return True
    return False


# Control: hidden palette, pointer motion must reach the program.
if not motion_reported():
    print("FAIL: motion not reported when palette is hidden (harness broken)")
    fail += 1
else:
    print("PASS: motion reaches the program while palette is hidden")

reply = q("palette show")
if "OK" not in reply:
    print("FAIL: palette show ->", repr(reply[:80]))
    fail += 1
time.sleep(0.4)

# Make the list empty so every click lands inside the panel without running or
# dismissing anything; the palette stays visible for the whole interaction.
xdo("type", "--delay", "30", "zzzznomatch")
time.sleep(0.3)

# Motion while visible must be swallowed. Repeat so a dropped event cannot
# mask a leak.
clear_events()
for _ in range(4):
    jiggle()
ev = read_events()
if ev:
    print("FAIL: motion reached the program while palette was visible:",
          repr(ev[:80]))
    fail += 1
else:
    print("PASS: motion swallowed while palette is visible")

# Press and release inside the panel: both must be swallowed.
clear_events()
xdo("mousemove", cx, cy)
time.sleep(0.1)
for _ in range(3):
    xdo("click", 1)
    time.sleep(0.2)
time.sleep(0.3)
ev = read_events()
if ev:
    print("FAIL: button press/release reached the program while palette was "
          "visible:", repr(ev[:80]))
    fail += 1
else:
    print("PASS: press/release swallowed while palette is visible")

# Hide, then mouse events must reach the program again.
q("palette hide")
time.sleep(0.3)
if not motion_reported():
    print("FAIL: motion not reported after palette closed (harness broken)")
    fail += 1
else:
    print("PASS: mouse events reach the program after palette closes")

sys.exit(1 if fail else 0)
PY
RC=$?

if [ $RC -ne 0 ] && [ -s "$TMP/st.err" ]; then
	echo "--- st stderr ---"
	cat "$TMP/st.err"
fi
if [ $RC -eq 0 ]; then echo "PALETTE-MOUSE-SMOKE: OK"; else echo "PALETTE-MOUSE-SMOKE: FAILED"; exit 1; fi
