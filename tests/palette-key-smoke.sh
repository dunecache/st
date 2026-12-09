#!/bin/bash
# Palette entry-key collision smoke test (#14): a configured palette key that
# collides with a shortcut must warn on stderr and yield (never open), while
# IPC must still open the palette. A free key must warn nothing and still open.
# Builds a throwaway st from config.def.h so the repository config.h is never
# touched; the two variants share objects (only x.o embeds config.h).
set -u
cd "$(dirname "$0")/.." || exit 1
ROOT=$PWD

for c in Xvfb python3 xdotool import make; do
	command -v "$c" >/dev/null || { echo "SKIP: $c not found"; exit 0; }
done

TMP=$(mktemp -d)
STPID=
XPID=
cleanup() {
	[ -n "$STPID" ] && kill "$STPID" 2>/dev/null
	[ -n "$XPID" ] && kill "$XPID" 2>/dev/null
	rm -rf "$TMP"
}
trap cleanup EXIT

# pick a free display (other smoke tests hard-code :94..:98; parallel runs may
# already own a number, so probe until Xvfb actually answers)
pick_display() {
	local n
	for n in $(seq 110 160); do
		Xvfb ":$n" -screen 0 800x600x24 >/dev/null 2>&1 &
		XPID=$!
		sleep 0.3
		if kill -0 "$XPID" 2>/dev/null &&
		   DISPLAY=":$n" xdotool getdisplaygeometry >/dev/null 2>&1; then
			DISP=":$n"; export DISPLAY=$DISP
			return 0
		fi
		kill "$XPID" 2>/dev/null; wait "$XPID" 2>/dev/null
	done
	XPID=
	return 1
}

# build_setup <dir>: fresh tree + a free-key config.h, fully built
build_setup() {
	mkdir -p "$1" || return 1
	cp "$ROOT"/*.c "$ROOT"/*.h "$ROOT/config.mk" "$ROOT/Makefile" "$1"/ 2>/dev/null
	build_variant "$1" 'ControlMask|ShiftMask' 'XK_F12' || return 1
	cp "$1/st" "$1/st-free" || return 1
}

# build_variant <dir> <pa_entry> <pa_entrykey>: recompile only x.o + relink
build_variant() {
	sed -e "s/^unsigned int pa_entry = 0;/unsigned int pa_entry = $2;/" \
	    -e "s/^unsigned long pa_entrykey = 0;/unsigned long pa_entrykey = $3;/" \
	    "$ROOT/config.def.h" > "$1/config.h"
	# only x.c includes config.h; make the other objects newer than it
	touch "$1"/*.o 2>/dev/null
	rm -f "$1/x.o"
	make -C "$1" >/dev/null 2>"$1/build.log" || {
		echo "FAIL: build $1"; cat "$1/build.log"; return 1;
	}
}

# start_st <bin> <tag>: launch and wait for the IPC socket
start_st() {
	RUNRT="$TMP/rt-$2"; mkdir -p "$RUNRT"
	export XDG_RUNTIME_DIR="$RUNRT"
	"$1" -t "st-$2" -e sh -c 'sleep 60' >/dev/null 2>"$TMP/$2.err" &
	STPID=$!
	SOCK="$RUNRT/st/latest"
	for _ in $(seq 60); do [ -S "$SOCK" ] && break; sleep 0.2; done
	[ -S "$SOCK" ]
}

stop_st() {
	[ -n "$STPID" ] && kill "$STPID" 2>/dev/null
	[ -n "$STPID" ] && wait "$STPID" 2>/dev/null
	STPID=
}

focus_st() {
	WID=
	for _ in $(seq 100); do
		WID=$(xdotool search --name "st-$1" 2>/dev/null | head -1)
		[ -n "$WID" ] && break
		sleep 0.1
	done
	[ -n "$WID" ] || return 1
	xdotool windowfocus "$WID" 2>/dev/null
}

snap() { import -window root -depth 8 "$1" 2>/dev/null; }

cat >"$TMP/diff.py" <<'PY'
import sys
def readppm(path):
    data = open(path, "rb").read()
    if data[:2] != b"P6":
        raise SystemExit("bad ppm")
    fields, i = [], 2
    while len(fields) < 3:
        if data[i:i+1] == b"#":
            while data[i:i+1] not in (b"\n", b""): i += 1
            continue
        if data[i:i+1].isspace(): i += 1; continue
        j = i
        while not data[i:i+1].isspace(): i += 1
        fields.append(int(data[j:i]))
    w, h, _ = fields
    return w, h, data[i+1:]
w, h, a = readppm(sys.argv[1])
_, _, b = readppm(sys.argv[2])
n = 0
for o in range(0, w * h * 3, 3):
    if abs(a[o] - b[o]) + abs(a[o+1] - b[o+1]) + abs(a[o+2] - b[o+2]) > 10:
        n += 1
print(n)
PY

pick_display || { echo "FAIL: no free X display"; exit 1; }

fail=0
bad() { echo "FAIL: $1"; fail=1; }

if ! build_setup "$TMP/src"; then exit 1; fi

# --- free key: no warning, key opens the palette ---
start_st "$TMP/src/st-free" free || { echo "FAIL: free st socket"; exit 1; }
sleep 1
if grep -qi 'collide' "$TMP/free.err"; then
	bad "warned about a free palette key"
else
	echo "PASS: no warning for a free palette key"
fi
if focus_st free; then
	snap "$TMP/free-before.ppm"
	xdotool key ctrl+shift+F12 2>/dev/null
	sleep 0.5
	snap "$TMP/free-after.ppm"
	n=$(python3 "$TMP/diff.py" "$TMP/free-before.ppm" "$TMP/free-after.ppm")
	if [ "$n" -gt 50 ]; then
		echo "PASS: free palette key opens the palette ($n px)"
	else
		bad "free palette key did not open the palette ($n px)"
	fi
else
	bad "could not focus free st window"
fi
stop_st

# --- colliding key: warning, key yields, IPC still opens ---
build_variant "$TMP/src" 'ControlMask|ShiftMask' 'XK_C' || exit 1
start_st "$TMP/src/st" collide || { echo "FAIL: collide st socket"; exit 1; }
sleep 1
if grep -qi 'collide' "$TMP/collide.err"; then
	echo "PASS: collision warns on stderr"
else
	bad "no collision warning on stderr"
fi
if focus_st collide; then
	snap "$TMP/collide-before.ppm"
	xdotool key ctrl+shift+c 2>/dev/null
	sleep 0.5
	snap "$TMP/collide-key.ppm"
	n=$(python3 "$TMP/diff.py" "$TMP/collide-before.ppm" "$TMP/collide-key.ppm")
	if [ "$n" -le 1000 ]; then
		echo "PASS: colliding palette key yields ($n px)"
	else
		bad "colliding palette key opened the palette ($n px)"
	fi
else
	bad "could not focus collide st window"
fi
python3 - "$SOCK" <<'PY'
import socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect(sys.argv[1]); s.sendall(b"palette show\n")
d = b""
while not (d.endswith(b".\n") or d.startswith(b"ERR")):
    x = s.recv(4096)
    if not x: break
    d += x
s.close()
sys.exit(0 if b"OK" in d else 1)
PY
if [ $? -eq 0 ]; then echo "PASS: IPC palette show accepted"; else bad "IPC palette show refused"; fi
sleep 0.5
snap "$TMP/collide-ipc.ppm"
n=$(python3 "$TMP/diff.py" "$TMP/collide-before.ppm" "$TMP/collide-ipc.ppm")
if [ "$n" -gt 50 ]; then
	echo "PASS: IPC opens the palette despite the collision ($n px)"
else
	bad "IPC did not open the palette ($n px)"
fi
stop_st

if [ $fail -eq 0 ]; then echo "PALETTE-KEY-SMOKE: OK"; else echo "PALETTE-KEY-SMOKE: FAILED"; exit 1; fi
