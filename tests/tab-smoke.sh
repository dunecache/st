#!/bin/bash
# Multi-tab smoke test (#22): create/switch/close round-trips over the IPC
# socket, stable monotonic ids, active markers, palette-driven switching and a
# key binding. Runs under Xvfb; also acts as the ASAN churn scenario when ST
# points at an instrumented binary.
set -u
cd "$(dirname "$0")/.." || exit 1
ST=${ST:-./st}

command -v Xvfb    >/dev/null || { echo "SKIP: Xvfb not found"; exit 0; }
command -v python3 >/dev/null || { echo "SKIP: python3 not found"; exit 0; }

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

ASAN_OPTIONS=detect_leaks=0 "$ST" -e sh -c 'sleep 60' 2>"$TMP/st.log" >/dev/null &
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

python3 - "$SOCK" "$WID" <<'PY'
import re, socket, subprocess, sys, time

sock, wid = sys.argv[1], sys.argv[2]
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
    return got

def tabs():
    out = q("tab list")
    rows = []
    for line in out.splitlines():
        if not line or line == "OK" or line == ".":
            continue
        p = line.split("\t")
        if len(p) < 2 or not p[0].isdigit():
            continue
        rows.append({"id": int(p[0]), "name": p[1],
                     "active": len(p) > 2 and p[2] == "active"})
    return rows

def active():
    for t in tabs():
        if t["active"]:
            return t
    return None

def field(name):
    m = re.search(r"%s\t(-?\d+)" % re.escape(name), q("info"))
    return int(m.group(1)) if m else -1

def newtab(arg=""):
    global fail
    got = expect("create tab %r" % arg, ("tab new " + arg).strip(), "OK")
    m = re.search(r"OK\n(\d+)\n", got)
    if not m:
        print("FAIL: tab new returned no id ->", repr(got[:80])); fail += 1
        return -1
    return int(m.group(1))

# --- initial state ------------------------------------------------------
rows = tabs()
if len(rows) == 1 and rows[0]["id"] >= 1:
    print("PASS: one initial tab with id", rows[0]["id"])
    id0 = rows[0]["id"]
else:
    print("FAIL: initial tab list ->", rows); fail += 1
    id0 = rows[0]["id"] if rows else -1

# --- create -------------------------------------------------------------
id1 = newtab("alpha")
rows = tabs()
if id1 > id0 and any(t["id"] == id1 and t["name"] == "alpha" for t in rows):
    print("PASS: tab new alpha id", id1)
else:
    print("FAIL: new tab missing/duplicate id ->", rows); fail += 1
if active() and active()["id"] == id1:
    print("PASS: new tab becomes active")
else:
    print("FAIL: new tab is not active ->", active()); fail += 1

id2 = newtab("beta")
if id2 > id1:
    print("PASS: tab ids are monotonic", id1, id2)
else:
    print("FAIL: tab ids not monotonic", id1, id2); fail += 1

id3 = newtab("")
if id3 > id2 and any(t["id"] == id3 for t in tabs()):
    print("PASS: unnamed tab created with id", id3)
else:
    print("FAIL: unnamed tab ->", id3); fail += 1

# --- title reflects the active tab -------------------------------------
def wtitle():
    if not wid:
        return ""
    try:
        return subprocess.run(["xdotool", "getwindowname", wid],
                              capture_output=True, text=True,
                              timeout=5).stdout.strip()
    except Exception:
        return ""

if not wid:
    print("SKIP: window title check (no xdotool/window)")
else:
    got = wtitle()
    if "beta" in got or "tab" in got:
        print("PASS: window title reflects active tab:", got)
    else:
        print("FAIL: title does not mention active tab ->", repr(got)); fail += 1

# --- switch by id -------------------------------------------------------
expect("switch to first tab", "tab switch %d" % id0, "OK")
if active() and active()["id"] == id0:
    print("PASS: tab switch by id moved active marker")
else:
    print("FAIL: switch did not move active marker ->", active()); fail += 1

expect("bad switch id is 400", "tab switch 999999", "ERR 400")
expect("missing switch id is 400", "tab switch", "ERR 400")

# --- palette-driven switch ---------------------------------------------
ws = field("active_ws")
expect("palette exec switches tab",
       "palette exec tab.%d.%d" % (ws, id2), "OK")
if active() and active()["id"] == id2:
    print("PASS: palette tab row switched to", id2)
else:
    print("FAIL: palette switch did not take ->", active()); fail += 1

# --- close --------------------------------------------------------------
expect("close active tab", "tab close %d" % id2, "OK")
rows = tabs()
if all(t["id"] != id2 for t in rows) and len(rows) >= 1:
    print("PASS: close removed active tab and kept a neighbor")
else:
    print("FAIL: close did not remove tab/keep neighbor ->", rows); fail += 1
if active() is not None:
    print("PASS: an active tab remains after close")
else:
    print("FAIL: no active tab after close"); fail += 1
expect("close unknown id is 400", "tab close %d" % id2, "ERR 400")

while len(tabs()) > 1:
    q("tab close %d" % tabs()[0]["id"])
rows = tabs()
if len(rows) == 1:
    print("PASS: closing down leaves one tab")
else:
    print("FAIL: close churn left", len(rows), "tabs"); fail += 1
before = rows[0]["id"]
q("tab close %d" % before)
rows = tabs()
if len(rows) == 1 and rows[0]["id"] == before:
    print("PASS: closing the last tab never reaches zero")
else:
    print("FAIL: last-tab close left", rows); fail += 1

# --- key binding switches tabs -----------------------------------------
idk = newtab("keyed")
q("tab switch %d" % before)
if not wid:
    print("SKIP: key-switch check (no xdotool/window)")
else:
    subprocess.run(["xdotool", "windowfocus", "--sync", wid], check=False)
    time.sleep(0.2)
    subprocess.run(["xdotool", "key", "--clearmodifiers", "alt+shift+Right"],
                   check=False)
    time.sleep(0.4)
    if active() and active()["id"] == idk:
        print("PASS: key binding switched to next tab", idk)
    else:
        print("FAIL: key binding did not switch ->", active()); fail += 1

# --- churn (also the ASAN scenario) ------------------------------------
for i in range(6):
    t = newtab("churn%d" % i)
    q("tab switch %d" % (id0 if i % 2 else t))
    q("palette exec tab.%d.%d" % (ws, t))
    q("tab close %d" % t)
expect("churn leaves st responsive", "ping", "pong")

sys.exit(1 if fail else 0)
PY
RC=$?

sleep 1
kill "$STPID" 2>/dev/null; STPID=
sleep 1
if grep -qE "ERROR|runtime error|SUMMARY" "$TMP/st.log"; then
	echo "TAB-SMOKE: FAILED (sanitizer findings)"
	grep -E "ERROR|runtime error|SUMMARY" "$TMP/st.log" | head
	exit 1
fi

if [ $RC -eq 0 ]; then echo "TAB-SMOKE: OK"; else echo "TAB-SMOKE: FAILED"; exit 1; fi
