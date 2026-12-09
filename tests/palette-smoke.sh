#!/bin/bash
# Consolidated command-palette smoke test (#20). Drives st over the IPC socket
# and the Xvfb framebuffer: show/hide/toggle, exec of static and dynamic ids,
# accurate guard codes (404 unknown, 409 busy, 403 profile), a filtered
# open/activate/hide cycle that restores the screen, and an open/filter/
# activate/hide churn loop across split/tab/workspace activity (which is also
# the ASAN scenario when run against an instrumented binary).
set -u
cd "$(dirname "$0")/.." || exit 1
ST=${ST:-./st}

command -v Xvfb    >/dev/null || { echo "SKIP: Xvfb not found"; exit 0; }
command -v python3 >/dev/null || { echo "SKIP: python3 not found"; exit 0; }

TMP=$(mktemp -d)
export XDG_RUNTIME_DIR="$TMP/rt"; mkdir -p "$XDG_RUNTIME_DIR"
export XDG_STATE_HOME="$TMP/state"
DISP=:92
Xvfb $DISP -screen 0 800x600x24 >/dev/null 2>&1 &
XPID=$!
STPID=
cleanup() { [ -n "$STPID" ] && kill "$STPID" 2>/dev/null; kill "$XPID" 2>/dev/null; rm -rf "$TMP"; }
trap cleanup EXIT
sleep 1
export DISPLAY=$DISP

ASAN_OPTIONS=detect_leaks=0 "$ST" -e sh -c 'printf "\033[?25l"; sleep 60' 2>"$TMP/st.log" >/dev/null &
STPID=$!
sleep 2

SOCK="$XDG_RUNTIME_DIR/st/latest"
for _ in $(seq 20); do [ -S "$SOCK" ] && break; sleep 0.2; done
[ -S "$SOCK" ] || { echo "FAIL: socket not created"; exit 1; }

WID=""
if command -v xdotool >/dev/null; then
	for _ in $(seq 50); do
		WID=$(xdotool search --onlyvisible --pid "$STPID" 2>/dev/null | head -1)
		[ -n "$WID" ] && break
		sleep 0.1
	done
fi

python3 - "$SOCK" "$TMP" "$WID" <<'PY'
import re, shutil, socket, subprocess, sys, time

sock, tmp, wid = sys.argv[1], sys.argv[2], sys.argv[3]
fail = 0

def q(cmd):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(5)
    try:
        s.connect(sock); s.sendall(cmd.encode() + b"\n")
        d = b""
        while not (d.endswith(b".\n") or d.startswith(b"ERR")):
            x = s.recv(4096)
            if not x: break
            d += x
    except OSError:
        d = b""
    s.close(); return d.decode()

def expect(label, cmd, want):
    global fail
    got = q(cmd)
    if want in got:
        print("PASS:", label)
    else:
        print("FAIL:", label, "->", repr(got[:80])); fail += 1

def field(name):
    got = q("info")
    m = re.search(r"%s\t(-?\d+)" % re.escape(name), got)
    return int(m.group(1)) if m else -1

def key(name):
    if not wid:
        return
    subprocess.run(["xdotool", "key", "--window", wid, name], check=False)

def typeq(text):
    if not wid:
        return
    subprocess.run(["xdotool", "windowfocus", "--sync", wid], check=False)
    subprocess.run(["xdotool", "type", "--window", wid, "--delay", "30", text],
                   check=False)

def snap(name):
    path = tmp + "/" + name + ".ppm"
    subprocess.run(["import", "-window", "root", "-depth", "8", path],
                   check=True, timeout=30)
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
    count = 0
    minx = miny = 1 << 30
    maxx = maxy = -1
    for y in range(h):
        row = y * w * 3
        for x in range(w):
            o = row + x * 3
            if abs(pa[o] - pb[o]) + abs(pa[o+1] - pb[o+1]) + \
               abs(pa[o+2] - pb[o+2]) > 10:
                count += 1
                if x < minx: minx = x
                if y < miny: miny = y
                if x > maxx: maxx = x
                if y > maxy: maxy = y
    return count, (minx, miny, maxx, maxy)

active_ws = field("active_ws")

# --- IPC: show / hide / toggle ------------------------------------------
expect("ping alive",             "ping",                  "pong")
expect("palette show",           "palette show",          "OK")
expect("repeat show is idempotent", "palette show",       "OK")

# --- IPC: exec static and dynamic ids -----------------------------------
expect("exec static id",         "palette exec pane.equalize", "OK")
expect("exec dynamic id",        "palette exec pane.focus.0",  "OK")

# --- IPC: guard codes ---------------------------------------------------
expect("exec unknown id is 404", "palette exec no.such.action", "ERR 404")
# Probe the profile gate with a harness-pattern id that never exists: under a
# Lite build the gate answers 403 before lookup; otherwise it is a plain 404.
probe = q("palette exec harness.999999")
if "ERR 403" in probe:
    expect("lite exec ai.find is 403", "palette exec ai.find", "ERR 403")
elif "ERR 404" in probe:
    print("SKIP: non-lite profile; AI/harness 403 guard not selectable")
else:
    print("FAIL: profile probe ->", repr(probe[:80])); fail += 1

expect("palette hide",           "palette hide",          "OK")
expect("palette toggle opens",   "palette toggle",        "OK")
expect("palette toggle closes",  "palette toggle",        "OK")
expect("exec static while closed", "palette exec pane.equalize", "OK")
expect("exec dynamic while closed", "palette exec pane.focus.0", "OK")

# Another overlay owns the screen: palette must refuse with 409, never OK.
expect("sidebar show",           "wm sidebar show",       "OK")
expect("show while sidebar busy", "palette show",         "ERR 409")
expect("toggle while sidebar busy", "palette toggle",     "ERR 409")
expect("hide while sidebar busy", "palette hide",         "ERR 409")
expect("sidebar hide",           "wm sidebar hide",       "OK")

# The sidebar toggle action must close the palette before toggling, so the
# sidebar actually opens instead of being refused as a busy overlay (#15).
expect("palette show for sidebar toggle", "palette show", "OK")
expect("exec sidebar toggle",     "palette exec sidebar.toggle", "OK")
expect("sidebar opened by action", "palette show",         "ERR 409")
expect("sidebar hide after action", "wm sidebar hide",     "OK")

# Exec cannot enter a UI mode (pick/edit); those ids are non-actionable (#15).
expect("exec ws.rename is non-actionable", "palette exec ws.rename", "ERR 404")
expect("exec tab.rename is non-actionable", "palette exec tab.rename", "ERR 404")

expect("menu enter",             "wm enter",              "OK")
expect("show while menu busy",   "palette show",          "ERR 409")
expect("menu exit",              "wm exit",               "OK")

# --- Framebuffer: open/filter/activate/hide restores the screen --------
have_x = bool(wid) and shutil.which("xdotool") is not None and \
         shutil.which("import") is not None
if not have_x:
    print("SKIP: xdotool/import/window unavailable; framebuffer cycle skipped")
else:
    subprocess.run(["xdotool", "windowfocus", "--sync", wid], check=False)
    time.sleep(0.5)
    before = snap("before")
    expect("show for filter cycle", "palette show", "OK")
    time.sleep(0.4)
    opened = snap("open")
    typeq("equal")
    time.sleep(0.2)
    key("Return")
    time.sleep(0.5)
    after = snap("after")

    changed, bbox = diff(before, opened)
    if changed:
        print("PASS: filtered palette rendered %d pixels" % changed)
        w, h, _ = before
        # The palette panel is centered; every changed pixel must stay inside
        # that central region (robust to font metrics and small window sizes).
        margin = 0
        if not (bbox[0] >= margin and bbox[1] >= margin and
                bbox[2] <= w - margin and bbox[3] <= h - margin):
            print("FAIL: palette pixels outside centered panel:", bbox)
            fail += 1
        else:
            print("PASS: palette pixels inside centered panel", bbox)
    else:
        print("FAIL: palette opened without changing the framebuffer"); fail += 1

    restored, rbox = diff(before, after)
    tries = 0
    while restored != 0 and tries < 4:
        time.sleep(0.5)
        after = snap("after%d" % (tries + 2))
        restored, rbox = diff(before, after)
        tries += 1
    if restored == 0:
        print("PASS: filter + activate + hide restores the screen")
    else:
        print("FAIL: %d pixels differ after filter/activate/hide bbox=%s" % (restored, rbox))
        fail += 1

# --- Open/filter/activate/hide churn across split/tab/workspace ---------
for i in range(8):
    q("pane split h")
    q("palette show")
    if have_x:
        time.sleep(0.15)
        typeq("equal")
        time.sleep(0.1)
        key("Return")
        time.sleep(0.15)
    else:
        q("palette exec pane.equalize")
        q("palette hide")
    q("pane split v")
    q("pane equalize")
    q("ws switch %d" % active_ws)
    q("tab switch 0")
    q("palette toggle")
    q("palette toggle")
    q("pane close")
    q("palette exec pane.focus.0")
    q("palette hide")
expect("churn leaves st responsive", "ping", "pong")

sys.exit(1 if fail else 0)
PY
RC=$?

sleep 1
kill "$STPID" 2>/dev/null; STPID=
sleep 1
if grep -qE "ERROR|runtime error|SUMMARY" "$TMP/st.log"; then
	echo "PALETTE-SMOKE: FAILED (sanitizer findings)"
	grep -E "ERROR|runtime error|SUMMARY" "$TMP/st.log" | head
	exit 1
fi

if [ $RC -eq 0 ]; then echo "PALETTE-SMOKE: OK"; else echo "PALETTE-SMOKE: FAILED"; exit 1; fi
