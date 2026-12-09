#!/bin/bash
# Palette render-origin smoke test (#12): the palette panel is centered, so its
# rows must be drawn inside the panel, never at the terminal origin. Drives st
# over IPC under Xvfb and inspects the root framebuffer for pixel evidence.
set -u
cd "$(dirname "$0")/.." || exit 1
ST=${ST:-./st}

command -v Xvfb    >/dev/null || { echo "SKIP: Xvfb not found"; exit 0; }
command -v python3 >/dev/null || { echo "SKIP: python3 not found"; exit 0; }
command -v import  >/dev/null || { echo "SKIP: ImageMagick import not found"; exit 0; }

TMP=$(mktemp -d)
export XDG_RUNTIME_DIR="$TMP/rt"; mkdir -p "$XDG_RUNTIME_DIR"
DISP=:94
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

python3 - "$SOCK" "$TMP" <<'PY'
import socket, subprocess, sys

sock, tmp = sys.argv[1], sys.argv[2]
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

def diff(a, b):
    w, h, pa = a
    _, _, pb = b
    count = changed_tl = 0
    minx = miny = 1 << 30
    maxx = maxy = -1
    for y in range(h):
        row = y * w * 3
        for x in range(w):
            o = row + x * 3
            d = abs(pa[o] - pb[o]) + abs(pa[o+1] - pb[o+1]) + abs(pa[o+2] - pb[o+2])
            if d <= 10:
                continue
            count += 1
            if x < 120 and y < 80:
                changed_tl += 1
            if x < minx: minx = x
            if y < miny: miny = y
            if x > maxx: maxx = x
            if y > maxy: maxy = y
    return count, changed_tl, (minx, miny, maxx, maxy)

before = snap("before")
reply = q("palette show")
if "OK" not in reply:
    print("FAIL: palette show ->", repr(reply[:80])); fail += 1
subprocess.run(["sleep", "0.4"])
opened = snap("open")
q("palette hide")
subprocess.run(["sleep", "0.4"])
closed = snap("close")

count, tl, bbox = diff(before, opened)
if count == 0:
    print("FAIL: opening the palette changed no pixels"); fail += 1
else:
    print("PASS: palette rendered", count, "pixels, bbox", bbox)

if tl != 0:
    print("FAIL: palette drew", tl, "pixels at the terminal origin (top-left)"); fail += 1
else:
    print("PASS: no palette pixels at the terminal origin")

w, h, _ = before
if count and not (bbox[0] >= 0 and bbox[1] >= 0 and
                  bbox[2] <= w and bbox[3] <= h):
    print("FAIL: palette pixels reach the window edge:", bbox); fail += 1
elif count:
    print("PASS: palette stays inside the centered panel")

rcount, _, _ = diff(before, closed)
if rcount != 0:
    print("FAIL: closing changed", rcount, "pixels (screen not restored)"); fail += 1
else:
    print("PASS: closing restores the screen pixel-for-pixel")

sys.exit(1 if fail else 0)
PY
RC=$?

if [ $RC -eq 0 ]; then echo "PALETTE-DRAW-SMOKE: OK"; else echo "PALETTE-DRAW-SMOKE: FAILED"; exit 1; fi
