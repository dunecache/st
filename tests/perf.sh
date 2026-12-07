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
