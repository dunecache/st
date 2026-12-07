# Implementation Plan: Feature A — Terminal Engine (Stage 1: Foundation)

## 1. Objective

Deliver a hardened, production-grade terminal engine core on the existing suckless st fork: accurate VT/XT emulation, robust PTY/shell lifecycle, bounded scrollback, Unicode/wide-glyph correctness, copy/paste + mouse, configurable fonts/colors/opacity, and TUI compatibility — all on Xlib/Xft with no GPU dependency, fast startup, and near-zero idle CPU.

## 2. Scope

**In scope (Stage 1):**
- Build/toolchain hygiene and warning-free baseline
- VT conformance gaps: DA2, DECRQM, OSC color queries (10/11/12 `?`; OSC 4 `?` explicitly ignored), synchronized updates (CSI `?2026`) isolated behind a `syncupdate` config knob **default off**
- Scrollback limit made configurable (compile-time `HISTSIZE` override) and audited for correctness across resize/alt-screen/externalpipe
- PTY/shell lifecycle audit (fork/openpty/TIOCSCTTY/SIGCHLD/TIOCSWINSZ/stty/TERM env)
- Unicode audit: UTF-8 decode/encode, `wcwidth` wide chars, boxdraw, braille, ligature (`hb.c`) interaction with selection/copy
- Configurability audit: font/font2/zoom, `colorname[]`+Xresources, `alpha` (`-A`, `changealpha`), border, cursor shape
- Clipboard/selection/mouse regression (PRIMARY/CLIPBOARD, OSC 52 set, bracketed paste, mouse modes 9/1000/1002/1003/1006/1004)
- Performance measurement harness + targets
- Minimal automated VT smoke tests (CPR/DA-based, Xvfb-driven, with per-assertion read timeouts)

**Out of scope (later features/sections):**
- Vi normal mode (`normalMode.c` — see §9, currently orphaned)
- Shell-integration OSC 7 / OSC 133 marks, OSC 52 query/read
- OSC 4 palette query reply (Stage 1 ignores it; reply plumbing deferred)
- Sixel rendering (`MODE_SIXEL` remains a documented no-op), sixel/graphics protocols
- Wayland/GPU backends, GPU compositing
- Runtime-reconfigurable scrollback (deferred; compile-time knob suffices for Stage 1)

## 3. Existing Architecture

| File | Role | Stage-1 relevance |
|---|---|---|
| `st.c` (2837 LOC) | VT parser (`tputc`/`twrite`/`csihandle`/`eschandle`/`strhandle`), screen/history (`Term`, `HISTSIZE=2000` at st.c:39, `hist[]` at st.c:132, `TLINE`/`TLINE_HIST` st.c:48-52), PTY (`ttynew`/`ttyread`/`ttywriteraw`/`ttyresize`), selection (`getsel`/`selscroll`), `draw()` (st.c:2801), `tsetmode` (st.c:1586) | Primary edit target |
| `st.h` | `Glyph` (u/mode/fg/bg = 16 bytes), attribute flags, extern config decls (`extern int allowaltscreen;` pattern for new knob), public API | Add `extern int syncupdate;` only; **no struct changes** |
| `x.c` (2439 LOC) | Xlib window, `pselect` event/latency loop (`run()` x.c:2063, draw call x.c:2163), Xft drawing, XIM, clipboard (`xclipcopy`/`clippaste`/`selpaste`), mouse (`mousereport`), alpha (`xloadcols`, `-A`), Xresources (`xrdb_load`), `zoom*`; **includes `config.h` (x.c:77)** — sole reader of `static uint su_timeout` (config.def.h:58); `static TermWindow win` (x.c:235, `win.mode` at x.c:103) | Sync timing state + timeout + accessors, `xgetmode`, warning fix, query plumbing |
| `win.h` | `win_mode` flags (incl. `MODE_BRCKTPASTE`, `MODE_MOUSE*`, `MODE_HIDE`, `MODE_FOCUS`, `MODE_APPCURSOR`), draw API, `void xsetmode(int, unsigned int);` (win.h:36) | Add `xgetmode`, `xsynchint`, `xsyncdefer` decls; `xquerycolorname` decl |
| `hb.c`/`hb.h` | Harfbuzz shaping, `ATTR_LIGA` | Audit only (ligature cells vs. selection/copy) |
| `boxdraw.c`/`boxdraw_data.h` | Direct box-drawing/braille rendering | Audit only |
| `config.def.h` | Fonts, colors, `alpha=1.0`, `su_timeout=200` (line 58, `static`), `minlatency/maxlatency` (8/33), shortcuts, `stty_args`, `termname` | Add `syncupdate` knob (non-static, `allowaltscreen` pattern); `HISTSIZE` docs surface |
| `config.mk` | `VERSION=0.8.5`, pkg-config deps (X11/Xft/fontconfig/freetype/harfbuzz/glib/gd), `STCFLAGS` (line 31), commented `# CC = c99` (line 41) | `CC = cc` fix, `-O2` in `STCFLAGS`, `HISTSIZE` override comment |
| `Makefile` | `SRC = st.c x.c boxdraw.c hb.c` | `test` target; do **not** add `normalMode.c` (§9) |
| `st.info` | terminfo (`st`, `st-256color`, `Tc`, `Ms`, `Ss`/`Se`) | Verify sync-update not needed; no change expected |

**Verified facts:** builds cleanly with `make CC=cc` (one `-Wdangling-else` warning at `x.c:422`); POSIX `.POSIX` make defaults `CC=c99`, which is absent on this host → bare `make` fails, and `CC ?= cc` does **not** help (CC is already defined by .POSIX defaults, so `?=` never fires); `Xvfb`/`xvfb-run` available; `expect` not available; no test suite exists; `csihandle` dispatches on `csiescseq.mode[0]` with `mode[1]` as second byte (st.c:1271-1273, 1721) and `csiescseq.priv` set on `?` (st.c:1254); `sizeof(Glyph)==16` (st.h:73-78); history rows are eagerly `xrealloc`'d to `col * sizeof(Glyph)` (st.c:2730-2736).

## 4. Technical Design

### 4.1 Stage 1 foundation (ordered phases)

**Phase 1 — Build baseline**
1. `config.mk`: set **`CC = cc`** (unconditional assignment — under `.POSIX` make `CC` already holds the unusable `c99` default, so `CC ?= cc` is a no-op; a makefile assignment still loses to a command-line `make CC=clang`, so user override keeps working). Keep pkg-config flags unchanged.
2. `config.mk`: make the optimization decision concrete — **prepend `-O2` to `STCFLAGS`**: `STCFLAGS = -O2 $(INCS) $(STCPPFLAGS) $(CPPFLAGS) $(CFLAGS)`. Because user `CFLAGS` expand *after* `-O2`, a user-supplied `CFLAGS=-O0`/`-Og` wins under last-flag-wins compiler semantics; default builds are `-O2`.
3. Fix `x.c:422` dangling-else warning (add explicit braces; preserve logic).
4. Result: `make clean && make` produces zero warnings on clang/gcc.

**Phase 2 — VT conformance gaps (`st.c`, `x.c`, `win.h`)**

1. **DA2**: reply `\033[>85;0;0c` (85 = st fork level) to `CSI > 0 c` / `CSI > c`. `csiparse` (st.c:1250-1269) does not hold `>` as a numeric prefix, so a `case '>'` keyed on `mode[1]=='c'` misses the common `CSI > 0 c` form. Specify: in `csiparse`, when `buf[0]=='>'` set `csiescseq.priv = 2` (distinct sentinel where priv==1 means `?`, priv==2 means `>`); leave `mode[0]`.. as the digits after `>`. Then in `csihandle`, `case 'c'` checks `csiescseq.priv == 2` → DA2 reply. `vtiden` stays for DA1/DECID (priv==1 path).

2. **Mode-state accessor (prerequisite for DECRQM):** `win` is `static TermWindow win` in x.c (x.c:235) so `win.mode` is unreachable from `st.c`. Add to x.c, declared in `win.h`:
   - `int xgetmode(unsigned int flag)` → returns `(win.mode & flag) ? 1 : 0`.
   - DECRQM mapping uses it for win.mode-backed modes only: 1↔`MODE_APPCURSOR`, 25↔`MODE_HIDE` (**inverted**: visible = set ⇒ `Pm = xgetmode(MODE_HIDE) ? 2 : 1`), 9↔`MODE_MOUSEX10`, 1000↔`MODE_MOUSEBTN`, 1002↔`MODE_MOUSEMOTION`, 1003↔`MODE_MOUSEMANY`, 1004↔`MODE_FOCUS`, 1006↔`MODE_MOUSESGR`, 2004↔`MODE_BRCKTPASTE`. Modes 6 (`term.c.state & CURSOR_ORIGIN`), 7 (`MODE_WRAP`), 47/1047/1049 (`MODE_ALTSCREEN`), 2026 (`MODE_SYNCUPDATE`) are read from `st.c`-local state.

3. **DECRQM** (`case '$'` with `csiescseq.mode[1]=='p'` and `csiescseq.priv`): correct reply format is **`CSI ? Ps ; Pm $ p`** — `Ps` = the mode number echoed back, `Pm` = `1` set / `2` reset / `0` not recognized. Example: `ESC [ ? 7 $ p` → `\033[?7;1$p`. Never repeat `Ps` in the `Pm` slot. Modes covered: 1, 6, 7, 25, 47, 1047, 1049, 1000, 1002, 1003, 1004, 1006, 2004, 2026.

4. **OSC color queries**: in `strhandle`, when OSC 10/11/12 arg is `?`, reply `\033]<n>;rgb:RRRR/GGGG/BBBB\033\\` (16-bit per channel). Expose `xquerycolorname(int idx)` in `x.c`, declared in `win.h`, returning static buffer. OSC 10/12 use `dc.col[]` `color` fields directly. **OSC 11 (bg)** uses an unpremultiplied store: `xloadcols` premultiplies `dc.col[defaultbg].color.*` by alpha, so the reply would report the dimmed background unless the raw color is preserved. Add file-static store set at `xloadcols` time *before* premultiplication and read it from `xquerycolorname(11)`. **OSC 4 (`?`) query: explicitly ignored — no reply.** Decided Stage-1 choice; palette-per-color plumbing deferred to a later section.

5. **Synchronized updates — isolated behind config knob (default off):**
   - **Config knob:** `int syncupdate = 0;` in `config.def.h` next to `su_timeout` (non-static, following the `allowaltscreen` pattern), `extern int syncupdate;` in `st.h`. Default **off** so the stage is *not* gated on this feature: with the knob off, `?2026h/l` is silently ignored (explicit `tsetmode` case that `break`s) and behavior is byte-identical to baseline.
   - **Mode bit:** `MODE_SYNCUPDATE` added to `enum term_mode` (st.c:57) — rides in the existing `term.mode` word; used by `tsetmode` and DECRQM. **No `Term` layout change.**
   - **Timing state lives entirely in `x.c`** (only `x.c` includes `config.h`, so `su_timeout` is reachable there): file-static `static struct timespec syncts; static int syncdefer;` in `x.c`. **`syncts` is NOT a `Term` field.**
   - **Accessors in `x.c`, declared in `win.h`:**
     - `void xsynchint(int on)` — called from `tsetmode` on 2026 set/reset. Set: `syncdefer = 1; clock_gettime(CLOCK_MONOTONIC, &syncts);` Reset: `syncdefer = 0;` (st.c also calls `tfulldirt()` on reset so deferred content flushes).
     - `int xsyncdefer(void)` — returns 1 while `syncupdate` is live, `syncdefer` is set, `su_timeout > 0`, and `TIMEDIFF(now, syncts) < su_timeout`; if the window expired it clears `syncdefer` and returns 0 (forced flush).
   - `tsetmode` (st.c): `case 2026:` → `if (!syncupdate) break;` else `MODBIT(term.mode, set, MODE_SYNCUPDATE); xsynchint(set); if (!set) tfulldirt();`
   - `draw()` (st.c:2801): **first statement** `if (xsyncdefer()) return;` — before `xstartdraw()`; dirty bits remain set.
   - `run()` (x.c): while `syncdefer` is active, clamp `timeout` to `min(timeout, remaining_ms_to_syncts_deadline)` (and if `timeout == -1`, set it to `remaining_ms`) so `pselect` wakes exactly at the deadline — no busy-wait, no missed flush. After expiry, normal latency loop resumes.
   - `su_timeout == 0` disables deferral entirely (`xsyncdefer` always returns 0).
   - DECRQM 2026 reads `IS_SET(MODE_SYNCUPDATE)` locally in `st.c`; with the knob off the bit can never be set → replies `;0$p` (not recognized).

**Phase 3 — Scrollback with limits (`st.c`, `config.def.h`, `config.mk`)**
1. Wrap the macro: `#ifndef HISTSIZE` / `#define HISTSIZE 2000` / `#endif` in `st.c`; add documented `HISTSIZE` override in `config.mk` (`CPPFLAGS += -DHISTSIZE=...` commented example) — suckless-style, zero runtime cost.
2. Audit all `HISTSIZE` uses: `TLINE`/`TLINE_HIST` (st.c:48-52), `kscrollup` bound (st.c:1139), `tscrollup/tscrolldown` hist swap (st.c:1155/1182), `tresize` hist realloc loop (st.c:2730), `externalpipe` history dump (st.c:2142). Confirm: (a) history only grows on primary-screen scroll-out (`copyhist=1`), (b) alt-screen never pollutes history, (c) selection over history rows works via `TLINE`, (d) memory cap — `sizeof(Glyph)==16`, so `HISTSIZE × cols × 16`:
   - default `HISTSIZE=2000`: **≈ 2.56 MB @ 80 cols** (2,560,000 B), **≈ 6.4 MB @ 200 cols** (6,400,000 B);
   - plus `Line hist[2000]` pointer array (16 KB) and per-row malloc bookkeeping (~≤64 KB) → budget **≈ 2.6 MB / ≈ 6.5 MB** respectively.
   - **Minimum sane `HISTSIZE` ≥ `term.row`:** ring/screen index math in `tresize`/`tscrollup`/`kscrollup` assumes `HISTSIZE >= term.row` for consistent `copyhist`/`kscrollup` behavior (not because of a negative index). Document as unsupported below the window height; recommend ≥ 2000 default.
3. Keep eager allocation; document cap math and the `HISTSIZE ≥ term.row` constraint in `st.1`/`config.mk` comment/`AGENTS.md`.

**Phase 4 — PTY/shell + Unicode + I/O audit (verify-only with targeted fixes, measurable criteria in §6)**
- PTY: `ttynew` (openpty/fork/setsid/TIOCSCTTY), `sigchld` reaping (no zombies), `ttyresize` pixel size, `stty_args`, env scrubbing (`COLUMNS/LINES/TERMCAP` unset, `TERM=st-256color`), `execsh` shell precedence (-e → utmp → $SHELL → passwd → config).
- I/O: `ttyread` leftover-byte/UTF-8 carry (st.c:843), `ttywriteraw` 256-byte flow control + pselect backpressure (st.c:896), `ttywrite` auto scroll-to-bottom on input (st.c:865); 1 MB bracketed paste completes within 10 s (no deadlock).
- Unicode: invalid-sequence → U+FFFD, `wcwidth==-1` fallback, `ATTR_WIDE`/`ATTR_WDUMMY` pairing (incl. `gp[1].mode == ATTR_WIDE` fixup at st.c:2636), boxdraw tagging in `tsetchar`, ligature cells (`ATTR_LIGA`) excluded from `ATTRCMP` — confirm `getsel` skips `ATTR_WDUMMY` and copies real runes only.
- Known limitation (document, don't fix): combining marks (`wcwidth==0`) overwrite the base cell — same as upstream st.

**Phase 5 — Configurability + input surface audit**
- Verify `font`/`font2` fallback, `zoom`/`zoomabs`/`zoomreset`, `-f`, Xresources `xrdb_load` (incl. `resources[]` prefs, `alpha`, `cursorshape`), `-A` alpha + 32-bit visual selection, `changealpha`.
- Verify selection: word/line snap, rectangular (`Mod1`), `forceselmod=Shift`, history-aware `TLINE`, double/triple click, `st-copyout` via `externalpipe`.
- Verify mouse: wheel scroll (`mkeys`/`mousescrollincrement`), reporting encodings incl. SGR, `MODE_MOUSESGR` release quirk (x.c:415), shift-to-select override (`forceselmod`).

**Phase 6 — Test harness + measurement (new `tests/` dir)**

*Read-timeout mechanics (no `expect` on this host):*
- Runner launches `st -e bash tests/vt-inner.sh` (bash required for `read -t`/`read -N`; guard with `command -v bash`, skip cleanly otherwise).
- Inner script: `stty raw -echo` on its own tty; helper `expect_str <pattern> <timeout_s>` loops `read -t "$t" -N 1 -r ch` until pattern matches or timeout (bash `read -t` returns >128 on timeout). **Every assertion has its own timeout (default 2 s)**; whole suite under `timeout 60 xvfb-run -a ./st -e bash ...` watchdog so a wedged st yields exit 124 and FAIL.
- Fallback if bash unavailable: `timeout 1 dd bs=1 count=<n> iflag=fullblock < /dev/tty` per read (exit 124 = timeout).
- Escape-sequence echoes drained before each query (discard pending input, write query, then `expect_str`).

`tests/vt-smoke.sh` assertions (each with its own timeout):
- DA1 → `\033[?6c`; DA2 → `\033[>85;0;0c`; DECID → DA1
- DSR 6 CPR correctness after `CUP`
- DECRQM round-trip in **correct format**: `printf '\033[?7$p'` → `\033[?7;1$p`; `printf '\033[?2004$p'` → `\033[?2004;1$p` after enable; mode 25 → `\033[?25;1$p` (visible) and `\033[?25;2$p` after `\033[?25l`; unknown mode (2026 with knob off) → `\033[?2026;0$p`; assert `Pm ∈ {0,1,2}` and `Ps` echoes the request
- DECRQM mode-echo (replaces un-testable bracketed-paste-wrap): enable/disable 2004 and assert `;1$p`/`;2$p`
- OSC 11 `?` → `rgb:` reply; OSC 4 `?` → **no reply within 1 s**
- Sync: `?2026h` … content … `?2026l` → process alive, subsequent CPR still answers (default knob-off: baseline path)
- Env: inner shell sees `TERM=st-256color`, `COLUMNS`/`LINES` unset
- `printf` of wide chars/box-drawing doesn't crash; `echo $?` gate

`tests/perf.sh`:
- **Start Xvfb once before any timing:** `Xvfb :99 -screen 0 1280x800x24 &`, poll until ready, `export DISPLAY=:99`, `fc-cache -f` once. Never wrap timed command in `xvfb-run` — only `./st` process timed (bash `TIMEFORMAT='%R'` around `./st -e true`), 3 runs median. Idle CPU/RSS sampled against same pre-started Xvfb.
- Metrics: startup wall time, `/proc/<pid>/stat` utime, `/proc/<pid>/status` VmRSS.
- Makefile `test:` target running `tests/vt-smoke.sh` (requires Xvfb; skip gracefully if absent).

## 5. Interfaces & Dependencies

- **New/changed public symbols:**
  - `win.h`: `const char *xquerycolorname(int);`, `int xgetmode(unsigned int);`, `void xsynchint(int);`, `int xsyncdefer(void);`
  - `st.h`: `extern int syncupdate;` (config knob, defined non-static in `config.def.h`)
  - No changes to `Glyph`, `Term` layout, or `draw()`/`tty*` signatures. `syncts`/`syncdefer` file-static in `x.c` — **not** `Term` fields. `su_timeout` stays `static` in `config.def.h`, read only inside `x.c`. `csiescseq` gains **no** field — DA2 rides on `priv==2`.
- **New config:** `syncupdate` (default 0/off); `HISTSIZE` becomes a `CPPFLAGS` knob; `su_timeout` becomes live (x.c only).
- **External deps (unchanged):** libX11, libXft, fontconfig, freetype2, harfbuzz, glib-2.0, libgd, libutil, libm, librt. No new libraries.
- **Cross-section dependencies:**
  - Later AI/shell-integration (OSC 7/133, OSC 52 query) build on `strhandle` — keep its OSC switch extensible (additive cases only).
  - Normal-mode feature must eventually add `normalMode.c` to `Makefile` `SRC` and wire `kpress` — Stage 1 must not touch `kpress` dispatch beyond warnings.
  - terminfo (`st.info`) unchanged; if DA2 string later advertised, update `st.info` + `tic` (not needed Stage 1).

## 6. Implementation Tasks

| # | Task | Files | Expected behavior | Depends on |
|---|---|---|---|---|
| 1 | Fix `CC = cc` (unconditional) and prepend `-O2` to `STCFLAGS` | `config.mk` | Bare `make` succeeds; default build optimized; `make CC=clang` / `CFLAGS=-O0` override | — |
| 2 | Fix dangling-else warning | `x.c:415-425` | Zero warnings; identical mouse-report logic | — |
| 3 | DA2 reply via `priv==2` sentinel | `st.c` (`csiparse` sets priv==2 on `>`; `csihandle case 'c'` replies) | `CSI > 0 c` → `\033[>85;0;0c` | — |
| 4 | Synchronized updates behind `syncupdate` knob (default off) + accessors | `st.c` (`enum term_mode`, `tsetmode`, `draw`), `x.c` (file-static `syncts`/`syncdefer`, `xsynchint`/`xsyncdefer`, `run()` clamp), `win.h`, `st.h`, `config.def.h` | Knob off: `?2026` ignored, baseline behavior. Knob on: no mid-frame redraw during 2026; forced flush ≤ `su_timeout`; `su_timeout==0` ⇒ immediate draw; no busy-loop | — |
| 5 | `xgetmode(unsigned int)` accessor | `x.c`, `win.h` | Returns `win.mode & flag` to `st.c` | — |
| 6 | DECRQM — reply `CSI ? Ps ; Pm $ p` (`Pm`=1/2/0) for 1/6/7/25/47/1047/1049/1000/1002/1003/1004/1006/2004/2026 | `st.c` (`csihandle case '$'`, `mode[1]=='p'`, `priv`) | Correct set/reset/not-recognized; mode 25 via inverted `xgetmode(MODE_HIDE)`; 2026 via `MODE_SYNCUPDATE` | 4, 5 |
| 7 | OSC 10/11/12 `?` query replies; OSC 4 `?` ignored (decided) | `st.c` (`strhandle`), `x.c`, `win.h` | `rgb:RRRR/GGGG/BBBB` ST-terminated from `color` fields; OSC 11 from unpremultiplied store; OSC 4 no reply | — |
| 8 | `HISTSIZE` compile-time override + docs (byte math, `HISTSIZE ≥ term.row`) | `st.c`, `config.mk` (comment), `st.1` (one line) | `-DHISTSIZE=N` changes ring size; default 2000; docs state ≈2.56 MB@80 / ≈6.4 MB@200 and min-size constraint | — |
| 9 | Scrollback correctness audit — measurable criteria A below | `st.c` (`TLINE*`, `kscroll*`, `tscroll*`, `tresize`, `externalpipe`) | Criteria A1–A6 pass; fixes only for demonstrated bugs | 8 |
| 10 | PTY/Unicode/config audit — measurable criteria B below | `st.c`, `x.c`, `config.def.h` | Criteria B1–B6 pass; fixes documented | — |
| 11 | VT smoke tests (timeout mechanics §4 Phase 6) | new `tests/vt-smoke.sh` (+ `Makefile` `test` target) | All §4 Phase 6 assertions pass under Xvfb; every read bounded by own timeout; suite bounded by `timeout 60` | 3, 4, 6, 7 |
| 12 | Perf harness + record baseline | new `tests/perf.sh` | st-process-only timing vs. pre-started Xvfb; numbers vs. §7 targets captured | 1 |

**Audit acceptance criteria (fold into `make test` where automatable, otherwise into manual checklist):**

**A — Scrollback (task 9):**
- A1: default build, `seq 1 10000`, scroll to oldest → line `1` visible; no crash.
- A2: ASAN/UBSAN build (`make clean && make CC=cc CFLAGS='-g -O1 -fsanitize=address,undefined'`) runs smoke suite plus scrollback scenario (`seq`, scroll-to-top, resize, alt-screen round-trip, externalpipe) with **zero** findings.
- A3: resize taller/shorter while scrolled into history → no OOB (ASAN) and history survives (externalpipe dump line count unchanged).
- A4: alt-screen round-trip (`less`/`tmux` enter + quit) → history byte-identical (externalpipe dump size before == after).
- A5: `-DHISTSIZE=64` test build at 80×24 starts, `seq 1 5000` + scroll + `st-copyout` dump works, no ASAN errors (64 ≥ 24 rows).
- A6: `HISTSIZE < term.row` limitation documented in `config.mk`/`st.1` (unsupported: ring/screen index math assumes `HISTSIZE >= term.row`).

**B — PTY/Unicode/config (task 10):**
- B1: `st -e sh -c 'exit 42'` → window closes, no zombie child (`sigchld` reaped).
- B2: env assertions automated in smoke: `TERM=st-256color`, `COLUMNS`/`LINES`/`TERMCAP` unset.
- B3: 1 MB paste with mode 2004 on completes within 10 s (backpressure path; no deadlock).
- B4: `printf '\377'` (invalid UTF-8) and `printf '中A\n'` (wide pairing incl. `ATTR_WDUMMY` fixup) under ASAN → no crash/OOB; U+FFFD visible.
- B5: config spot-check: `-f "Font:pixelsize=10"`, `-A 0.5`, `-g 100x30`, zoom keys, one Xresources font override — verified manually per checklist item 6.
- B6: ligature yank round-trip in `nvim`/`helix` does not corrupt runes.

**Validation checklist (run in order):**
1. `make clean && make` → 0 warnings, `./st -e true` exits 0.
2. `make test` (Xvfb) → vt-smoke green.
3. Manual (live X): `vim`, `htop`, `tmux`, `less`, `fzf` render; alt-screen enter/exit restores scrollback (A4).
4. Mouse: select/copy (`Ctrl-Shift-C`), paste (`Ctrl-Shift-V`, middle-click), wheel scrolls history, `tmux`/`vim` mouse mode captures clicks, `Shift` forces selection. **Real X-selection paste with 2004 on → observe `\033[200~...\033[201~` wrapped (manual observation, not automated).**
5. Unicode: `printf` CJK/emoji/box-drawing/braille; `tree` borders via boxdraw; ligatures in `nvim`/`helix` don't corrupt yank (B6).
6. Config: `config.h` font/colors/`alpha`; `st -A 0.8` transparency; `zoom` keys; Xresources override (B5).
7. Scrollback: `seq 1 10000`, scroll to oldest; resize while scrolled (A3); `st-copyout` dump (A4); `HISTSIZE=64` build sanity (A5); alpha-reset etc. still work.
8. Performance: run `tests/perf.sh` (pre-started Xvfb, st-only timing), compare to targets.
9. `make install` (DESTDIR staging) → `tic -sx st.info` unaffected; `st --help` shows `-A/-f/-g` flags.

## 7. Acceptance Criteria / Performance Targets

- **Startup:** `time ./st -e true` ≤ **100 ms** wall (warm fontconfig cache), ≤ **150 ms** cold — measured only for the `st` process against an already-running Xvfb (perf.sh starts Xvfb first; `xvfb-run` startup excluded).
- **Idle CPU:** `st -e sleep 30` under pre-started Xvfb: ≤ **0.5%** CPU averaged over 10 s steady cursor (`cursorshape=2`); ≤ **2%** with blinking cursor (800 ms blink).
- **Idle RSS:** ≤ **30 MB** at 80×24 with `HISTSIZE=2000` (`VmRSS` after 5 s idle; scrollback budget ≈2.6 MB per §4 Phase 3).
- **Throughput:** `st -e sh -c 'seq 1 500000'` completes with no visible stall; sustained parse ≥ **10 MB/s**; draw latency within configured `[8, 33]` ms.
- **Input latency:** key → pty write < **5 ms** (`ttywrite` synchronous).
- **VT conformance:** 100% of `tests/vt-smoke.sh` assertions pass (incl. DECRQM `CSI ? Ps ; Pm $ p` format and OSC 4 no-reply); unknown sequences log-and-ignore (never die).
- **Correctness:** no ASAN/UBSAN findings on smoke suite + scrollback scenario (A2).
- **Scope guard:** no new runtime dependencies; no GPU APIs; `make` works with a single command; `syncupdate` ships **off** by default.

## 8. Testing Strategy

- **Automated (Stage 1):** `tests/vt-smoke.sh` — `st -e bash` self-reporting child reading replies from its own pty under `xvfb-run`; covers DA1/DA2/DECID, CPR, DECRQM (correct format incl. 25-inversion and 2026-not-recognized), DECRQM mode-echo, OSC 11 query, OSC 4 no-reply, sync liveness, TERM env, wide-char crash check. Timeout mechanics: `stty raw -echo` + bash `read -t/-N` per assertion (2 s each), whole suite under `timeout 60`; `expect` unavailable, fallback `timeout N dd bs=1 count=n iflag=fullblock`. Exit code gates `make test`.
- **Automated perf:** `tests/perf.sh` — pre-starts Xvfb and warms fontconfig before timing; times only `./st -e true` (3 runs median); idle utime via `/proc`, VmRSS snapshot; PASS/FAIL vs. §7 thresholds (env-overridable).
- **Automated audit scenarios:** ASAN/UBSAN build of smoke suite + scrollback scenario (criteria A2–A5); env assertion (B2) folded into smoke.
- **Manual regression checklist** (§6 items 3-8, criteria A1/A3/A4, B4–B6) — required before Stage-1 sign-off; no GUI automation (`expect` absent; no xdotool confirmed).
- **Edge cases:** resize during history scroll; `DECCOLM`-less col shrink (`term.maxcol` quirk, st.c:2693 — verify no OOB on shrink); `SIGCHLD` on child exit; 1 MB paste with 2004 (≤10 s); OSC terminated by BEL vs ST; UTF-8 split across `ttyread` boundaries; `MODE_ALTSCREEN` + `kscrollup` (must not enter history).

## 9. Risks & Open Questions

1. **`normalMode.c` is orphaned** — present in repo/AGENTS.md but absent from `Makefile` `SRC` and unreferenced by `x.c`/`st.c`. Stage 1 does not wire it (belongs to normal-mode section); do not assume vi-mode works despite AGENTS.md. *Open question: confirm normal mode is a separate feature/section.*
2. **`term.maxcol` resize quirk** (st.c:2693-2760): columns never shrink below historical max; `tclearregion` clamps to `maxcol`, not `col`. Risk of subtle OOB/misrender on shrink. Stage 1 = audit; fix only if a concrete bug is demonstrated.
3. **Sync-update + latency loop interaction (highest-risk item):** deferral inside `draw()` plus timeout clamp in `run()` must not busy-loop with `minlatency/maxlatency`. Mitigation: isolated behind `syncupdate` knob, default off — stage not gated on it; if clamp problematic, ship knob-off (baseline behavior) and defer feature without renumbering tasks 5–12.
4. **Color query source of truth:** `dc.col[]` holds premultiplied alpha for `defaultbg` — OSC 11 reply must use unpremultiplied store, not `pixel` or premultiplied `color`.
5. **`CC=c99` POSIX default** may reappear if `config.mk` edit reverted (`?=` will not fix — document why); record `make CC=cc` in AGENTS.md build section.
6. **DA2 patch-level string** (`85`) is arbitrary — adopt once; changing later may confuse TUI capability caches.
7. **No headless display in default env** (`DISPLAY` unset) — automated tests via `xvfb-run` (smoke) or pre-started `Xvfb` (perf); manual tests need user's X session.
8. **`HISTSIZE < term.row` unsupported** (ring/screen index math assumes `HISTSIZE >= term.row`) — documented, not fixed; a runtime clamp would be needed for full safety (out of Stage 1 scope).
9. **DECRQM is a new CSI path** (`case '$'`) in `csihandle` — must not disturb existing intermediate-byte handling; smoke covers known and unknown modes.

## 10. Handoff Instructions

1. **Baseline first:** run `make clean && make CC=cc`; confirm the single `x.c:422` warning and `./st -e true` behavior before editing anything. Commit baseline separately if needed.
2. **Execute tasks in order 1→12** (table §6): 1–3 and 5 are independent; **4 must precede 6** (DECRQM 2026 needs sync mode bit/accessors), **5 must precede 6** (`xgetmode`); 7 is independent; 8 precedes 9; 11 needs 3+4+6+7; 12 needs 1. Keep changes suckless-style: C89/C99, tabs, minimal comments (only where file already comments heavily).
3. **Edit map:** DA2/DECRQM/OSC-query/mode bit → `st.c` only. Sync timing state (`syncts`, `syncdefer`, `su_timeout` reads, `run()` clamp, `xsynchint`/`xsyncdefer`) → `x.c` only (plus `win.h` decls). `xgetmode` → `x.c` + `win.h`. `syncupdate` knob → `config.def.h` + `extern` in `st.h`. `HISTSIZE` → top of `st.c`. Build → `config.mk` only. Tests → new `tests/` + `Makefile` `test` target (keep `.POSIX`; guard Xvfb with `command -v`).
4. **Do not:** touch `normalMode.*`, `hb.c`, `boxdraw*.c` (audit only), `st.info`, add dependencies, change `Glyph`/`Term` field order (`syncts` stays file-static in `x.c`), enable `syncupdate` by default, reply to OSC 4 queries, or implement OSC 7/133/52-query (later sections).
5. **Verify:** `make clean && make` (0 warnings) → `make test` → `tests/perf.sh` vs §7 → audit criteria A1–A6 and B1–B6 → manual checklist §6 items 3-8 on live X → re-run `make clean && make` once more.
6. **Report back:** warning-free build proof, smoke-test output, perf numbers (startup/idle CPU/RSS), audit criteria results (A/B), any `term.maxcol` findings, confirmation that `syncupdate` ships off by default, and confirmation of whether `normalMode.c` wiring was left untouched.
