#!/bin/bash
# VT conformance smoke tests for st. Runs st -e bash under Xvfb; the child
# queries its own pty, writes PASS/FAIL to a result file (fd 3), and the parent
# reads it back. Each read is bounded by `read -t`, the whole suite by `timeout`.
set -u
cd "$(dirname "$0")/.." || exit 1
ST=${ST:-./st}

command -v Xvfb     >/dev/null || { echo "SKIP: Xvfb not found";     exit 0; }
command -v xvfb-run >/dev/null || { echo "SKIP: xvfb-run not found"; exit 0; }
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
rd() { # keep reading until the terminator arrives or an 8s deadline passes
	local delim="$1" chunk rc end=$((SECONDS + 8))
	resp=""
	while [ "$SECONDS" -lt "$end" ]; do
		IFS= read -r -t 2 -d "$delim" chunk; rc=$?
		resp+="$chunk"
		if [ $rc -eq 0 ]; then
			resp+="$delim"
			return 0
		fi
		[ $rc -le 128 ] && return 1   # EOF before the terminator
	done
	return 1
}
drain() { while IFS= read -r -t 0.05 -n 1 _; do :; done; }
chk() { # label expected substring
	case "$resp" in
	*"$2"*) echo "PASS: $1" >&3; pass=$((pass+1));;
	*) echo "FAIL: $1 (got: $(printf '%q' "$resp"))" >&3; fail=$((fail+1));;
	esac
}
chk_eq() { # label exact expected reply
	if [ "$resp" = "$2" ]; then
		echo "PASS: $1" >&3; pass=$((pass+1))
	else
		echo "FAIL: $1 (got: $(printf '%q' "$resp"))" >&3; fail=$((fail+1))
	fi
}
chk_re() { # label extended regex
	if [[ "$resp" =~ $2 ]]; then
		echo "PASS: $1" >&3; pass=$((pass+1))
	else
		echo "FAIL: $1 (got: $(printf '%q' "$resp"))" >&3; fail=$((fail+1))
	fi
}
# q: discard pending input, send a query, then read up to its terminator
q() { drain; printf '%b' "$1"; rd "$2"; }
# warm up fallback fonts so the first CJK render does not stall later reads
printf '界\r'; sleep 1; drain
q '\033[c' c;             chk DA1 '?6c'
q '\033[>c' c;            chk DA2 '>85;0;0c'
q '\033Z' c;              chk DECID '?6c'
q '\033[6n' R;            chk CPR '[1;1R'
q '\033[?7$p' p;          chk DECRQM7 '?7;1$p'
# DECRQM reports Pm in {0,1,2} for every supported mode
pmok=1
for m in 1 6 9 47 1000 1002 1003 1004 1006; do
	q "\033[?${m}\$p" p
	[[ "$resp" =~ \?${m}\;([012])\$p$ ]] || {
		echo "FAIL: DECRQM-Pm-range mode $m (got: $(printf '%q' "$resp"))" >&3
		pmok=0
	}
done
if [ "$pmok" = 1 ]; then
	echo "PASS: DECRQM-Pm-range" >&3; pass=$((pass+1))
else
	fail=$((fail+1))
fi
# bracketed paste enable/disable round-trip
q '\033[?2004h\033[?2004$p' p; chk DECRQM2004-on '?2004;1$p'
q '\033[?2004l\033[?2004$p' p; chk DECRQM2004-off '?2004;2$p'
# cursor visibility enable/disable round-trip (DECTCEM, mode 25)
q '\033[?25l\033[?25$p' p;    chk DECRQM25-off '?25;2$p'
q '\033[?25h\033[?25$p' p;    chk DECRQM25-on '?25;1$p'
# synchronized update begin/end must parse and leave the pty responsive
q '\033[?2026h\033[?2026$p' p
chk_re DECRQM2026-valid '\?2026\;[012]\$p'
q '\033[?2026l\033[6n' R; chk SYNC-end '[1;1R'
# '>' is a DA2-only sentinel and must not leak into DECSET/DECRQM (issue #6)
q '\033[?2004l\033[>2004h\033[?2004$p' p; chk GT2004-ignored '?2004;2$p'
q '\033[>4$p\033[6n' R
chk_eq GT-DECRQM-noreply $'\033[1;1R'
# a secondary ('>') sequence on any other final byte must be ignored too,
# e.g. '>' + CUD must not move the cursor (issue #6, general scoping)
q '\033[>1B\033[6n' R
chk_eq GT-CUD-ignored $'\033[1;1R'
# inner shell environment (Phase 4 PTY/env audit)
if [ "$TERM" = st-256color ]; then
	echo "PASS: TERM" >&3; pass=$((pass+1))
else
	echo "FAIL: TERM (got: ${TERM:-unset})" >&3; fail=$((fail+1))
fi
if ! printenv COLUMNS >/dev/null 2>&1 && ! printenv LINES >/dev/null 2>&1; then
	echo "PASS: ENV-no-COLUMNS-LINES" >&3; pass=$((pass+1))
else
	echo "FAIL: ENV-no-COLUMNS-LINES (COLUMNS/LINES exported to child)" >&3; fail=$((fail+1))
fi
# wide glyphs + box drawing must not crash the parser/renderer
q '界─│┌┐\r\033[6n' R; chk WIDE-BOX '[1;1R'
q '\033]11;?\033\\' '\'
case "$resp" in
*rgb:*/*/*) echo "PASS: OSC11" >&3; pass=$((pass+1));;
*) echo "FAIL: OSC11 (got: $(printf '%q' "$resp"))" >&3; fail=$((fail+1));;
esac
# OSC 4 must answer with nothing before the CPR reply (issue #6)
q '\033]4;1;?\033\\\033[6n' R
chk_eq OSC4-noreply $'\033[1;1R'
echo "RESULT: pass=$pass fail=$fail" >&3
exit $(( fail > 0 ))
EOF
chmod +x "$CHILD"

timeout 60 xvfb-run -a "$ST" -e bash "$CHILD" >/dev/null 2>&1
cat "$RES"
grep -q 'RESULT: pass=[0-9]* fail=0' "$RES" || { echo "VT-SMOKE: FAILED"; exit 1; }
echo "VT-SMOKE: OK"
