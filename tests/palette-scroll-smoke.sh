#!/bin/bash
# Palette scroll-into-view smoke test (#17): arrow key navigation must keep the
# selected row inside the visible window, and wheel scrolling must clamp to list
# bounds. Drives st over IPC plus X key/button events under Xvfb and inspects the
# root framebuffer. Uses a short geometry so the item list overflows the panel.
set -u
cd "$(dirname "$0")/.." || exit 1
ST=${ST:-./st}

command -v Xvfb    >/dev/null || { echo "SKIP: Xvfb not found"; exit 0; }
command -v python3 >/dev/null || { echo "SKIP: python3 not found"; exit 0; }
command -v import  >/dev/null || { echo "SKIP: ImageMagick import not found"; exit 0; }
command -v xdotool >/dev/null || { echo "SKIP: xdotool not found"; exit 0; }

TMP=$(mktemp -d)
export XDG_RUNTIME_DIR="$TMP/rt"; mkdir -p "$XDG_RUNTIME_DIR"
DISP=:95
Xvfb $DISP -screen 0 800x600x24 >/dev/null 2>&1 &
XPID=$!
STPID=
cleanup() { [ -n "$STPID" ] && kill "$STPID" 2>/dev/null; kill "$XPID" 2>/dev/null; rm -rf "$TMP"; }
trap cleanup EXIT
sleep 1
export DISPLAY=$DISP

# short window: 10 rows means the palette shows ~7 rows while the list holds
# at least the six static actions plus ws/pane/tab rows
"$ST" -g 50x10 -e sh -c 'sleep 60' >/dev/null 2>&1 &
STPID=$!
sleep 2

SOCK="$XDG_RUNTIME_DIR/st/latest"
for _ in $(seq 20); do [ -S "$SOCK" ] && break; sleep 0.2; done
[ -S "$SOCK" ] || { echo "FAIL: socket not created"; exit 1; }

WID=""
for _ in $(seq 50); do
    WID=$(xdotool search --onlyvisible --pid "$STPID" 2>/dev/null | head -1)
    [ -n "$WID" ] && break
    sleep 0.1
done
[ -n "$WID" ] || { echo "FAIL: st window not found"; exit 1; }

python3 - "$SOCK" "$TMP" "$WID" <<'PY'
import socket, subprocess, sys

sock, tmp, wid = sys.argv[1], sys.argv[2], sys.argv[3]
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

def key(name, times=1):
    for _ in range(times):
        subprocess.run(["xdotool", "key", "--window", wid, name], check=False)
        subprocess.run(["sleep", "0.03"])

def wheel(button, times):
    subprocess.run(["xdotool", "mousemove", "--window", wid, "100", "100"],
                   check=False)
    subprocess.run(["xdotool", "click", "--repeat", str(times),
                    "--delay", "20", str(button)], check=False)

def snap(name):
    path = tmp + "/" + name + ".ppm"
    subprocess.run(["import", "-window", "root", "-depth", "8", path], check=True)
    return readppm(path)

def readppm(path):
    data = open(path, "rb").read()
    if data[:2] != b"P6":
        raise SystemExit("FAIL: expected binary PPM from import")
    fields, i = [], 2
    while len(fields) < 3:
        if data[i:i+1] == b"#":
            while data[i:i+1] not in (b"\n", b""): i += 1
            continue
        if data[i:i+1].isspace(): i += 1; continue
        j = i
        while not data[i:i+1].isspace(): i += 1
        fields.append(int(data[j:i]))
    w, h, mx = fields
    if mx != 255:
        raise SystemExit("FAIL: expected 8-bit PPM from import")
    return w, h, data[i+1:]

def white(p, w, x, y):
    o = (y * w + x) * 3
    return p[o] > 190 and p[o+1] > 190 and p[o+2] > 190

def rows(img, lo, hi):
    w, h, p = img
    groups, cur = [], None
    for y in range(h):
        n = sum(1 for x in range(w) if white(p, w, x, y))
        frac = n / float(w)
        if lo < frac < hi:
            if cur is None: cur = [y, y]
            else: cur[1] = y
        else:
            if cur and cur[1] - cur[0] >= 4: groups.append(tuple(cur))
            cur = None
    if cur and cur[1] - cur[0] >= 4: groups.append(tuple(cur))
    return groups

def open_palette():
    reply = q("palette show")
    if "OK" not in reply:
        print("FAIL: palette show ->", repr(reply[:80]))
        return False
    subprocess.run(["sleep", "0.4"])
    return True

subprocess.run(["xdotool", "windowfocus", "--sync", wid], check=False)

# --- selection follows the viewport ---
if open_palette():
    img = snap("open")
    if not rows(img, 0.3, 2.0):
        print("FAIL: could not locate the palette's selected row"); fail += 1
    # eight Downs lands the selection past the ~7 visible rows
    key("Down", 8)
    subprocess.run(["sleep", "0.4"])
    img = snap("nav")
    bands = rows(img, 0.3, 2.0)
    if bands:
        print("PASS: selected row stays visible after arrowing past the window", bands[0])
    else:
        print("FAIL: selection scrolled off-screen (no highlighted row visible)"); fail += 1
    q("palette hide")
    subprocess.run(["sleep", "0.3"])

# --- wheel scroll clamps to list bounds ---
if open_palette():
    wheel(5, 50)            # scroll far past the end of the list
    subprocess.run(["sleep", "0.4"])
    img = snap("wheel")
    # count rendered item/header text rows; over-scrolling leaves a blank tail
    texts = rows(img, 0.002, 0.3)
    if len(texts) >= 5:
        print("PASS: wheel stops at list bounds (%d rows still filled)" % len(texts))
    else:
        print("FAIL: wheel scrolled past list bounds (only %d rows filled)"
              % len(texts)); fail += 1
    q("palette hide")

sys.exit(1 if fail else 0)
PY
RC=$?

if [ $RC -eq 0 ]; then echo "PALETTE-SCROLL-SMOKE: OK"; else echo "PALETTE-SCROLL-SMOKE: FAILED"; exit 1; fi
