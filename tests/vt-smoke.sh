#!/bin/bash
# VT conformance smoke tests for st. Runs st -e bash under Xvfb; the child
# queries its own pty, writes PASS/FAIL to a result file (fd 3), and the parent
# reads it back. Each read is bounded by `read -t`, the whole suite by `timeout`.
set -u
cd "$(dirname "$0")/.." || exit 1
ST=${ST:-./st}

command -v Xvfb  >/dev/null || { echo "SKIP: Xvfb not found";  exit 0; }
command -v bash  >/dev/null || { echo "SKIP: bash not found";  exit 0; }

RES=$(mktemp)
CHILD=$(mktemp)
trap 'rm -f "$RES" "$CHILD"' EXIT
export ST_RESULT="$RES"

cat >"$CHILD" <<'EOF'
#!/bin/bash
exec 3>"$ST_RESULT"       # results here; stdout stays the pty for queries
stty raw -echo
pass=0; fail=0
rd() { IFS= read -r -t 2 -d "$1" resp; resp="${resp}$1"; }
chk() { # label expected
	case "$resp" in
	*"$2"*) echo "PASS: $1" >&3; pass=$((pass+1));;
	*) echo "FAIL: $1 (got: $(printf '%q' "$resp"))" >&3; fail=$((fail+1));;
	esac
}
printf '\033[c';       rd c; chk DA1 '?6c'
printf '\033[>c';      rd c; chk DA2 '>85;0;0c'
printf '\033Z';        rd c; chk DECID '?6c'
printf '\033[6n';      rd R; chk CPR '[1;1R'
printf '\033[?7$p';    rd p; chk DECRQM7 '?7;1$p'
printf '\033[?2004h'
printf '\033[?2004$p'; rd p; chk DECRQM2004 '?2004;1$p'
printf '\033[?25$p';   rd p; chk DECRQM25 '?25;1$p'
printf '\033[?2026$p'; rd p; chk DECRQM2026 '?2026;0$p'
printf '\033]11;?\033\\'
IFS= read -r -t 2 -d '\' resp
case "$resp" in
*rgb:*/*/*) echo "PASS: OSC11" >&3; pass=$((pass+1));;
*) echo "FAIL: OSC11 (got: $(printf '%q' "$resp"))" >&3; fail=$((fail+1));;
esac
printf '\033]4;1;?\033\\\033[6n'
rd R; chk OSC4-noreply '[1;1R'
echo "RESULT: pass=$pass fail=$fail" >&3
exit $(( fail > 0 ))
EOF
chmod +x "$CHILD"

timeout 60 xvfb-run -a "$ST" -e bash "$CHILD" >/dev/null 2>&1
cat "$RES"
grep -q 'RESULT: pass=[0-9]* fail=0' "$RES" || { echo "VT-SMOKE: FAILED"; exit 1; }
echo "VT-SMOKE: OK"
