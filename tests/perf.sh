#!/bin/bash
# Performance harness for st. Measures startup->exit latency, idle CPU, and
# resident memory on Xvfb. Thresholds are env-overridable; the script
# prints PASS/SKIP/FAIL per check and exits nonzero if any check fails.
set -u
cd "$(dirname "$0")/.." || exit 1
ST=${ST:-./st}
N=${N:-3}
IDLE_SECONDS=${IDLE_SECONDS:-10}
MAX_STARTUP_MS=${MAX_STARTUP_MS:-1000}
MAX_IDLE_CPU=${MAX_IDLE_CPU:-0.5}
MAX_RSS_MB=${MAX_RSS_MB:-30}

fails=0
SKIP_RC=2
pass() { echo "PASS: $1"; }
skip() { echo "SKIP: $1"; }
fail() { echo "FAIL: $1"; fails=$((fails + 1)); }

command -v Xvfb >/dev/null || { skip "Xvfb not found"; exit 0; }
command -v getconf >/dev/null || { skip "getconf not found"; exit 0; }

# Warm the font cache so the first launch is not penalised.
command -v fc-cache >/dev/null && fc-cache -f >/dev/null 2>&1 || :

DISP=:99
Xvfb $DISP -screen 0 1024x768x24 >/dev/null 2>&1 &
XPID=$!
trap 'kill $XPID 2>/dev/null' EXIT
sleep 1
export DISPLAY=$DISP

# startup latency: median of N direct runs (no timeout wrapper). A watchdog
# kills a hung instance so a missing display cannot block the suite; if that
# happens the run simply measures as a large latency and fails the threshold.
STARTUP_GUARD=${STARTUP_GUARD:-10}
times=()
for _ in $(seq "$N"); do
	t0=$(date +%s%N)
	"$ST" -e sh -c 'exit 0' >/dev/null 2>&1 &
	spid=$!
	( sleep "$STARTUP_GUARD"; kill -9 "$spid" 2>/dev/null ) &
	wd=$!
	wait "$spid" 2>/dev/null
	t1=$(date +%s%N)
	kill "$wd" 2>/dev/null
	wait "$wd" 2>/dev/null
	times+=($(( (t1 - t0) / 1000000 )))
done
mapfile -t sorted < <(printf '%s\n' "${times[@]}" | sort -n)
median=${sorted[$(( N / 2 ))]}
echo "startup latency (ms, median of $N): $median (runs: ${times[*]})"
[ "$median" -le "$MAX_STARTUP_MS" ] \
	&& pass "startup ${median}ms <= ${MAX_STARTUP_MS}ms" \
	|| fail "startup ${median}ms > ${MAX_STARTUP_MS}ms"

# idle CPU: percentage of one core averaged over IDLE_SECONDS
HZ=$(getconf CLK_TCK 2>/dev/null || echo 100)
"$ST" -e sleep $(( IDLE_SECONDS + 5 )) >/dev/null 2>&1 &
SPID=$!
sleep 1
u0=$(awk '{print $14+$15}' /proc/$SPID/stat 2>/dev/null || echo 0)
t0=$(date +%s%N)
sleep "$IDLE_SECONDS"
u1=$(awk '{print $14+$15}' /proc/$SPID/stat 2>/dev/null || echo 0)
t1=$(date +%s%N)
kill $SPID 2>/dev/null
wait $SPID 2>/dev/null
cpu=$(awk -v d=$(( u1 - u0 )) -v hz="$HZ" -v ns=$(( t1 - t0 )) \
	'BEGIN { s = ns / 1e9; printf "%.3f", (s > 0 ? d / hz / s * 100 : 0) }')
echo "idle CPU (% of one core over ${IDLE_SECONDS}s): $cpu"
awk -v c="$cpu" -v m="$MAX_IDLE_CPU" 'BEGIN { exit !(c <= m) }' \
	&& pass "idle CPU ${cpu}% <= ${MAX_IDLE_CPU}%" \
	|| fail "idle CPU ${cpu}% > ${MAX_IDLE_CPU}%"

# RSS and switch latency across pane counts, driven over IPC
tmpbase=${TMPDIR:-/tmp}
export XDG_RUNTIME_DIR="$tmpbase/st-perf-$$"
mkdir -p "$XDG_RUNTIME_DIR"
export XDG_STATE_HOME="$tmpbase/st-perf-state-$$"
"$ST" -e sh -c 'sleep 60' >/dev/null 2>&1 &
SPID=$!
trap 'kill $XPID $SPID 2>/dev/null; rm -rf "$XDG_RUNTIME_DIR" "$XDG_STATE_HOME"' EXIT
sleep 2
SOCK="$XDG_RUNTIME_DIR/st/latest"
for _ in $(seq 20); do [ -S "$SOCK" ] && break; sleep 0.2; done

# baseline RSS check even without IPC/python
rss0=$(awk '/^VmRSS:/ {print $2}' /proc/$SPID/status 2>/dev/null || echo 0)
if [ -n "$rss0" ] && [ "$rss0" -gt 0 ]; then
	echo "baseline VmRSS: $(( rss0 / 1024 )) MB"
	if awk -v kb="$rss0" -v mb="$MAX_RSS_MB" 'BEGIN { exit !(kb <= mb*1024) }'; then
		pass "baseline RSS $(( rss0 / 1024 ))MB <= ${MAX_RSS_MB}MB"
	else
		fail "baseline RSS $(( rss0 / 1024 ))MB > ${MAX_RSS_MB}MB"
	fi
else
	skip "baseline VmRSS unreadable"
fi

if [ -S "$SOCK" ] && command -v python3 >/dev/null; then
	python3 - "$SOCK" "$SPID" "$MAX_RSS_MB" "$SKIP_RC" <<'PY'
import socket, sys, time, os
sock, stpid, maxrss, skip_rc = sys.argv[1], int(sys.argv[2]), float(sys.argv[3]), int(sys.argv[4])
def q(cmd):
	s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
	s.settimeout(2)
	try:
		s.connect(sock)
		s.sendall(cmd.encode() + b"\n")
		d = b""
		while not (d.endswith(b".\n") or d.startswith(b"ERR")):
			x = s.recv(4096)
			if not x:
				break
			d += x
		return d
	finally:
		s.close()
def rss():
	try:
		with open("/proc/%d/status" % stpid) as f:
			for line in f:
				if line.startswith("VmRSS"):
					return int(line.split()[1])
	except OSError:
		pass
	return None
bad = 0
skipped = 0
try:
	q("ping")
	n = 1
	for target in (1, 4, 8):
		while n < target:
			resp = q("pane split h")
			if resp.startswith(b"ERR") or not resp.endswith(b".\n"):
				print("SKIP: pane split failed (%d panes)" % n)
				skipped = 1
				break
			n += 1
		if skipped:
			break
		t0 = time.time()
		for _ in range(50):
			q("ping")
		dt = (time.time() - t0) / 50 * 1000
		kb = rss()
		if kb is None:
			print("SKIP: VmRSS unreadable for pid %d" % stpid)
			skipped = 1
			break
		print("  panes=%d  RSS=%d kB  ping=%.2f ms" % (n, kb, dt))
		if kb > maxrss * 1024:
			print("FAIL: pane RSS %d kB > %.0f MB" % (kb, maxrss))
			bad = 1
	if not skipped:
		try:
			t0 = time.time()
			for _ in range(50):
				q("wm sidebar show"); q("wm sidebar hide")
			dt = (time.time() - t0) / 100 * 1000
			print("  sidebar show/hide=%.2f ms (mean of 100)" % dt)
		except OSError as e:
			print("note: sidebar timing skipped (%s)" % e)
except OSError as e:
	print("SKIP: IPC unavailable (%s)" % e)
	skipped = 1
if bad:
	sys.exit(1)
if skipped:
	sys.exit(skip_rc)
sys.exit(0)
PY
	rc=$?
	case $rc in
		0) pass "RSS <= ${MAX_RSS_MB}MB at 1/4/8 panes" ;;
		"$SKIP_RC") ;;
		*) fail "pane RSS check errored (rc=$rc)" ;;
	esac
else
	skip "IPC or python3 unavailable; pane-count RSS not measured"
fi

kill $SPID 2>/dev/null
if [ "$fails" -eq 0 ]; then
	echo "PERF: OK"
	exit 0
fi
echo "PERF: FAILED ($fails check(s))"
exit 1
