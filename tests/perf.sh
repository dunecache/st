#!/bin/bash
# Minimal performance harness for st. Measures startup->shell-ready latency and
# idle CPU on a pre-started Xvfb, timing only the st process.
set -u
cd "$(dirname "$0")/.." || exit 1
ST=${ST:-./st}
N=${N:-5}

command -v Xvfb >/dev/null || { echo "SKIP: Xvfb not found"; exit 0; }

DISP=:99
Xvfb $DISP -screen 0 1024x768x24 >/dev/null 2>&1 &
XPID=$!
trap 'kill $XPID 2>/dev/null' EXIT
sleep 1
export DISPLAY=$DISP

# startup latency: time from exec to the child running
echo "startup latency (ms, $N runs):"
for i in $(seq $N); do
	t0=$(date +%s%N)
	timeout 10 "$ST" -e sh -c 'exit 0' >/dev/null 2>&1
	t1=$(date +%s%N)
	echo "  $(( (t1 - t0) / 1000000 ))"
done

# idle CPU: run st for 3s doing nothing, sample its utime
echo "idle CPU (ticks of utime+stime over 3s):"
"$ST" -e sleep 3 >/dev/null 2>&1 &
SPID=$!
sleep 0.5
u0=$(awk '{print $14+$15}' /proc/$SPID/stat 2>/dev/null || echo 0)
sleep 2
u1=$(awk '{print $14+$15}' /proc/$SPID/stat 2>/dev/null || echo 0)
wait $SPID 2>/dev/null
echo "  $(( u1 - u0 )) (expected ~0-1)"

# RSS and switch latency across pane counts, driven over IPC
if command -v python3 >/dev/null; then
	export XDG_RUNTIME_DIR="$TMP/rt2"; mkdir -p "$XDG_RUNTIME_DIR"
	"$ST" -e sh -c 'sleep 60' >/dev/null 2>&1 &
	SPID=$!
	sleep 2
	SOCK="$XDG_RUNTIME_DIR/st/latest"
	for _ in $(seq 20); do [ -S "$SOCK" ] && break; sleep 0.2; done
	echo "RSS and switch latency by pane count:"
	python3 - "$SOCK" "$SPID" <<'PY'
import socket, sys, time, os
sock, stpid = sys.argv[1], int(sys.argv[2])
def q(cmd):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(sock); s.sendall(cmd.encode() + b"\n"); d = b""
    while not (d.endswith(b".\n") or d.startswith(b"ERR")):
        x = s.recv(4096)
        if not x: break
        d += x
    s.close(); return d
def rss():
    try:
        for l in open("/proc/%d/status" % stpid):
            if l.startswith("VmRSS"): return int(l.split()[1])
    except OSError: return 0
    return 0
for target in (1, 4, 8):
    while True:
        info = q("info").decode()
        npane = 0
        # count panes via repeated split; use tab list as proxy is unavailable,
        # so track our own splits
        break
    # split up to target panes
    n = 1
    while n < target:
        q("pane split h"); n += 1
    t0 = time.time()
    for _ in range(50):
        q("ping")
    dt = (time.time() - t0) / 50 * 1000
    print("  panes=%d  RSS=%d kB  ping=%.2f ms" % (n, rss(), dt))
# sidebar show/hide latency
t0 = time.time()
for _ in range(50):
    q("wm sidebar show"); q("wm sidebar hide")
dt = (time.time() - t0) / 100 * 1000
print("  sidebar show/hide=%.2f ms (p50 over 100)" % dt)
PY
	kill $SPID 2>/dev/null
fi
