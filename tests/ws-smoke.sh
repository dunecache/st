#!/bin/bash
# Multi-workspace smoke test (#23): create/switch/close round-trips over the
# IPC socket, stable monotonic ids, active markers, per-workspace active tab
# and pane, palette-driven switching and a key binding. Runs under Xvfb; also
# acts as the ASAN churn scenario when ST points at an instrumented binary.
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

def names():
    out = q("ws list")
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
    for w in names():
        if w["active"]:
            return w
    return None

def field(name):
    m = re.search(r"(?m)^%s\t(-?\d+)" % re.escape(name), q("info"))
    return int(m.group(1)) if m else -1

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

def active_tab():
    for t in tabs():
        if t["active"]:
            return t
    return None

def newws(arg=""):
    global fail
    got = expect("create ws %r" % arg, ("ws new " + arg).strip(), "OK")
    m = re.search(r"OK\n(\d+)\n", got)
    if not m:
        print("FAIL: ws new returned no id ->", repr(got[:80])); fail += 1
        return -1
    return int(m.group(1))

def newtab(arg=""):
    global fail
    got = expect("create tab %r" % arg, ("tab new " + arg).strip(), "OK")
    m = re.search(r"OK\n(\d+)\n", got)
    if not m:
        print("FAIL: tab new returned no id ->", repr(got[:80])); fail += 1
        return -1
    return int(m.group(1))

# --- initial state ------------------------------------------------------
rows = names()
if len(rows) == 1 and rows[0]["id"] >= 1 and rows[0]["active"]:
    print("PASS: one initial active workspace with id", rows[0]["id"])
    id0 = rows[0]["id"]
else:
    print("FAIL: initial ws list ->", rows); fail += 1
    id0 = rows[0]["id"] if rows else -1
if field("active_ws") == id0:
    print("PASS: info active_ws matches the list")
else:
    print("FAIL: info active_ws ->", field("active_ws")); fail += 1

# --- create -------------------------------------------------------------
id1 = newws("alpha")
rows = names()
if id1 > id0 and any(w["id"] == id1 and w["name"] == "alpha" for w in rows):
    print("PASS: ws new alpha id", id1)
else:
    print("FAIL: new ws missing/duplicate id ->", rows); fail += 1
if active() and active()["id"] == id1 and field("active_ws") == id1:
    print("PASS: new workspace becomes active")
else:
    print("FAIL: new workspace is not active ->", active()); fail += 1

id2 = newws("beta")
if id2 > id1 and active() and active()["id"] == id2:
    print("PASS: workspace ids are monotonic", id1, id2)
else:
    print("FAIL: ws ids not monotonic/active", id1, id2, active()); fail += 1

# --- title reflects the active workspace --------------------------------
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
    if "beta" in got:
        print("PASS: window title reflects active workspace:", got)
    else:
        print("FAIL: title does not mention active workspace ->", repr(got)); fail += 1

id3 = newws("")
if id3 > id2 and any(w["id"] == id3 for w in names()):
    print("PASS: unnamed workspace created with id", id3)
else:
    print("FAIL: unnamed ws ->", id3); fail += 1

# --- switch by id -------------------------------------------------------
expect("switch to first ws", "ws switch %d" % id0, "OK")
if active() and active()["id"] == id0 and field("active_ws") == id0:
    print("PASS: ws switch by id moved active marker")
else:
    print("FAIL: switch did not move active marker ->", active()); fail += 1
expect("bad switch id is 400", "ws switch 999999", "ERR 400")
expect("missing switch id is 400", "ws switch", "ERR 400")

# --- a workspace remembers its active tab and pane ----------------------
expect("switch to alpha", "ws switch %d" % id1, "OK")
idt = newtab("gamma")
if active_tab() and active_tab()["id"] == idt:
    print("PASS: tab created in alpha is active there")
else:
    print("FAIL: gamma tab not active ->", active_tab()); fail += 1
expect("split alpha tab", "pane split h", "OK")
expect("focus second pane", "pane focus 1", "OK")
if field("pane") == 1:
    print("PASS: second pane focused in alpha")
else:
    print("FAIL: pane focus did not take ->", field("pane")); fail += 1

expect("switch away to main", "ws switch %d" % id0, "OK")
if active_tab() and active_tab()["id"] != idt:
    print("PASS: switching away shows the other workspace's tab")
else:
    print("FAIL: tab from alpha leaked into main ->", active_tab()); fail += 1
expect("switch back to alpha", "ws switch %d" % id1, "OK")
if active_tab() and active_tab()["id"] == idt:
    print("PASS: workspace returned to its active tab", idt)
else:
    print("FAIL: alpha did not restore its active tab ->", active_tab()); fail += 1
if field("pane") == 1:
    print("PASS: workspace returned to its active pane")
else:
    print("FAIL: alpha did not restore its active pane ->", field("pane")); fail += 1

# --- palette-driven switch ---------------------------------------------
expect("palette exec switches ws",
       "palette exec ws.%d" % id2, "OK")
if active() and active()["id"] == id2:
    print("PASS: palette workspace row switched to", id2)
else:
    print("FAIL: palette ws switch did not take ->", active()); fail += 1
if active() and active()["id"] == id2:
    print("PASS: ws list marks the active workspace")
else:
    print("FAIL: ws list has no active marker ->", names()); fail += 1

# --- close --------------------------------------------------------------
expect("switch to alpha for close", "ws switch %d" % id1, "OK")
expect("close active workspace", "ws close %d" % id1, "OK")
rows = names()
if all(w["id"] != id1 for w in rows) and len(rows) >= 1:
    print("PASS: close removed active workspace and kept a neighbor")
else:
    print("FAIL: close did not remove ws/keep neighbor ->", rows); fail += 1
if active() is not None:
    print("PASS: an active workspace remains after close")
else:
    print("FAIL: no active workspace after close"); fail += 1
expect("close unknown id is 400", "ws close %d" % id1, "ERR 400")

# closing down never reaches zero
maxid = max(w["id"] for w in names())
while len(names()) > 1:
    victim = names()[0]["id"]
    maxid = max(maxid, victim)
    q("ws close %d" % victim)
rows = names()
if len(rows) == 1:
    print("PASS: closing down leaves one workspace")
else:
    print("FAIL: close churn left", len(rows), "workspaces"); fail += 1
before = rows[0]["id"]
expect("closing the last workspace is harmless", "ws close %d" % before, "OK")
rows = names()
if len(rows) == 1 and rows[0]["id"] == before:
    print("PASS: closing the last workspace never reaches zero")
else:
    print("FAIL: last-workspace close left", rows); fail += 1

# ids are monotonic across close; never reused
idm = newws("mono")
if idm > maxid:
    print("PASS: workspace ids are not reused after close", idm, ">", maxid)
else:
    print("FAIL: workspace id reused", idm, "<=", maxid); fail += 1
q("ws close %d" % idm)

# --- key binding switches workspaces -----------------------------------
ida = newws("keya")
idb = newws("keyb")
first = names()[0]["id"]
second = names()[1]["id"]
q("ws switch %d" % first)
if not wid:
    print("SKIP: key-switch check (no xdotool/window)")
else:
    subprocess.run(["xdotool", "windowfocus", "--sync", wid], check=False)
    time.sleep(0.2)
    subprocess.run(["xdotool", "key", "--clearmodifiers", "alt+shift+Up"],
                   check=False)
    time.sleep(0.4)
    if active() and active()["id"] == second:
        print("PASS: key binding switched to next workspace", second)
    else:
        print("FAIL: key binding did not switch ->", active()); fail += 1

# --- #24 indicators: rename refreshes title; inactive rename does not ---
idr1 = newws("ind1")
idr2 = newws("ind2")  # active now
expect("rename active ws via IPC", "ws rename %d ind2renamed" % idr2, "OK")
if not wid:
    print("SKIP: title-after-ws-rename check (no xdotool/window)")
elif "ind2renamed" in wtitle():
    print("PASS: window title follows active workspace rename:", wtitle())
else:
    print("FAIL: title after ws rename ->", repr(wtitle())); fail += 1
expect("rename inactive ws via IPC", "ws rename %d ind1renamed" % idr1, "OK")
rows = names()
if any(w["id"] == idr1 and w["name"] == "ind1renamed" for w in rows) \
   and active() and active()["id"] == idr2:
    print("PASS: inactive workspace renamed in list, active unchanged")
else:
    print("FAIL: inactive ws rename list state ->", rows, active()); fail += 1
if wid and "ind1renamed" in wtitle():
    print("FAIL: title took inactive ws name ->", repr(wtitle())); fail += 1
idt24 = newtab("tabind1")
expect("rename active tab via IPC", "tab rename tabind1renamed", "OK")
if not wid:
    print("SKIP: title-after-tab-rename check (no xdotool/window)")
elif "tabind1renamed" in wtitle():
    print("PASS: window title follows active tab rename:", wtitle())
else:
    print("FAIL: title after tab rename ->", repr(wtitle())); fail += 1
if active_tab() and active_tab()["name"] == "tabind1renamed":
    print("PASS: tab list marks renamed active tab")
else:
    print("FAIL: tab list active marker after rename ->", tabs()); fail += 1
expect("palette show with many ws/tabs", "palette show", "OK")
expect("palette hide", "palette hide", "OK")
q("ws close %d" % idr2); q("ws close %d" % idr1)

# --- review fix: tab switch crosses workspaces; info ws compat ---
xwa = newws("xwsA")
xta = newtab("xtabA")
xwb = newws("xwsB")
expect("tab switch crosses workspace", "tab switch %d" % xta, "OK")
if active() and active()["id"] == xwa and active_tab() and active_tab()["id"] == xta:
    print("PASS: IPC tab switch crossed to workspace of tab")
else:
    print("FAIL: tab switch cross-ws ->", active(), active_tab()); fail += 1
if field("ws") == len(tabs()):
    print("PASS: info ws field counts tabs in active ws")
else:
    print("FAIL: info ws compat ->", field("ws"), len(tabs())); fail += 1

# --- churn (also the ASAN scenario) ------------------------------------
for i in range(6):
    w = newws("churn%d" % i)
    newtab("ct%d" % i)
    q("pane split h")
    q("ws switch %d" % ida)
    q("palette exec ws.%d" % w)
    q("ws close %d" % w)
expect("churn leaves st responsive", "ping", "pong")

sys.exit(1 if fail else 0)
PY
RC=$?

sleep 1
kill "$STPID" 2>/dev/null; STPID=
sleep 1
if grep -qE "ERROR|runtime error|SUMMARY" "$TMP/st.log"; then
	echo "WS-SMOKE: FAILED (sanitizer findings)"
	grep -E "ERROR|runtime error|SUMMARY" "$TMP/st.log" | head
	exit 1
fi

if [ $RC -eq 0 ]; then echo "WS-SMOKE: OK"; else echo "WS-SMOKE: FAILED"; exit 1; fi
