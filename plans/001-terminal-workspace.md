# Implementation Plan: Feature B — Terminal Workspace Management

## 1. Objective

Add tabs, split panes, workspaces, project grouping, session restoration, quick switching, independent working directories, and process-aware terminal management to the st fork — on top of the Feature A terminal engine — while keeping the suckless philosophy: C89/C99, Xlib backend, no GPU, no daemon, no threads, no mandatory global shortcuts, no Super+Space, no interception of ordinary terminal shortcuts, lightweight idle CPU, and bounded memory.

## 2. Scope

**In scope (Stage 2):**
- Per-pane state factorization: `curp` pointer + macros so every pane carries its own `Term`/`Selection`/`TCursor`/PTY fd/pid — single pane remains byte-identical to Feature A.
- Binary split-pane tree per tab: horizontal/vertical splits, nested arbitrary depth, configurable gap, per-pane geometry computed recursively.
- Tabs per workspace; multiple workspaces; workspace/project naming; rename tabs & workspaces; quick switch across all workspaces (flat cycle).
- Process-aware management: independent cwd per pane (child `chdir` before exec), dead-pane auto-close with sibling promotion, last-leaf legacy exit parity, zombie-free reaping.
- Session persistence: SQLite schema for workspace/tab/pane tree + cwd/title/cmd; debounced 500 ms writes; `st -R [name]` restore; lazy open only when enabled (Lite profile ⇒ zero SQLite touch).
- IPC server for stctl: Unix domain socket, line protocol, verbs for ws/tab/term/pane/session/wm (Feature D consumes this surface verbatim).
- Interaction mode (overlay, quick-switch panel, rename) — transient, zero reserved screen space, Esc to close, exact pixel restore on exit.
- Adaptive profiles Lite/Balanced/Performance (max panes, persistence on/off).
- TOML-friendly config structs (parser lands in a later stage; field names are the TOML contract).
- Tests + perf harness extensions.

**Out of scope (later features/sections):**
- Feature A VT parser changes (`csihandle`, `tputc`, `strhandle`, `csiparse`, `tsetmode` remain untouched).
- Built-in AI chat/editor/runtime, agent orchestration, model management (explicitly out of scope per product spec).
- TOML parser (config structs only).
- `stctl` CLI client binary (Feature D).
- Normal mode (`normalMode.c` remains orphaned, not in `Makefile` `SRC`).
- Wayland/GPU backends, threads, mandatory global shortcuts, Super+Space.
- Shell-integration OSC 7/133 marks, OSC 52 query/read.
- Runtime-reconfigurable scrollback (Feature A compile-time knob stays).

## 3. Existing Architecture

Reference files and Feature A additions that must not be broken:
- `st.c` (2837 LOC): `Term`/`Selection`/`TCursor` globals, `ttynew`/`ttyread`/`ttywriteraw`/`ttyresize`/`draw()`/`sigchld`/`main()` (`run` at x.c:2063, `draw` at st.c:2801, `sigchld`, `ttystdio`...), `HISTSIZE` guard added by Feature A.
- `st.h`: `Glyph` (16 bytes), `Term`, `Selection`, `TCursor`, extern config decls; Feature A adds `extern int syncupdate;` and `HISTSIZE` wrap.
- `x.c` (2439 LOC): Xlib window, `pselect` event/latency loop `run()` (:2063), draw call (:2163), `kpress` (:1987), `bpress`, mouse report, Xft drawing, alpha, Xresources, zoom; includes `config.h` (sole reader of Feature A's `static uint su_timeout`).
- `win.h`: `win_mode` flags, draw API; Feature A adds `xgetmode`, `xsynchint`, `xsyncdefer`, `xquerycolorname` decls.
- `config.def.h`: fonts, colors, `alpha`, `su_timeout`, `minlatency/maxlatency`, shortcuts, `stty_args`, `termname`; Feature A adds `int syncupdate = 0;`.
- `config.mk`: `VERSION=0.8.5`, pkg-config deps, `STCFLAGS`; Feature A adds `CC = cc`, `-O2` in `STCFLAGS`.
- `Makefile`: `SRC = st.c x.c boxdraw.c hb.c`.
- Feature A gate items: `syncupdate` knob (default off), `xsyncdefer()` first in `draw()`, `#ifndef HISTSIZE`, `tests/vt-smoke.sh`, `tests/perf.sh`.

**Verified facts:** `make clean && make` → 0 warnings (after Feature A); `./st -e true` exits 0; `make test` green; single-pane behavior is the Feature A baseline; `normalMode.c` absent from `SRC`; no threads/daemon/GPU anywhere.

## 4. Technical Design

### 4.1 Stage 2 foundation (ordered phases)

**Phase 0 — Feature A gate (verify only).**
Confirm `syncupdate`, `xsyncdefer`, `#ifndef HISTSIZE`, `tests/` present and `make test` green. Abort and land Feature A first if absent. Commit baseline separately.

**Phase 1 — Per-pane state factorization (`st.c`/`st.h`).**
Move `Term`, `Selection`, `TCursor` typedefs and the `#ifndef HISTSIZE` guard from `st.c` to `st.h`. Introduce a single `curp` pointer to the active `WmPane` plus macros keeping VT code textually identical:

```c
#define term  (curp->term)
#define sel   (curp->sel)
#define cmdfd (curp->cmdfd)
#define pid   (curp->pid)
```

All existing `term.`/`sel.`/`cmdfd`/`pid` references compile unchanged (audit: no `.term` members or local `term` shadows conflict). `st.c` exports `void stsetpane(WmPane *p)` (sets `curp`, clears selection only on explicit pane switch); `wm.c` owns pane lifetime and calls it. `ttyread` uses `curp->rbuf/rlen` instead of its static buffer. `main()` order: `wminit()` (creates default workspace/tab/pane) → `stsetpane()` → `tnew()` → `xinit()` → `selinit()` → `run()`.

Rewrite `ttynew` → `ttynewpane(WmPane *p, const char *cwd, char *cmd, char **args)`: same openpty/fork/setsid/TIOCSCTTY/`execsh` body, but child does `if (cwd) chdir(cwd);` before `execsh`; parent stores fd/pid into `p` (no global assignment). `-l`/`-o` modes keep window-level single-pane semantics.

Rewrite `sigchld`: reap via `wmchildexited(p, stat)`. Single-pane parity: if exiting child is the only leaf, replicate today's behavior exactly (`die()`/exit semantics as current); otherwise close that leaf and redistribute the split.

**Phase 2 — Data structures & layout engine (`wm.c`/`wm.h`).**

```c
typedef struct WmNode WmNode;
struct WmNode {
	WmNode *parent, *a, *b;   /* a/b NULL ⇔ leaf */
	int split;                 /* 0 leaf, 'h', 'v' */
	float ratio;               /* fraction of space given to child a */
	WmPane *pane;              /* non-NULL ⇔ leaf */
};
typedef struct { int x, y, w, h; } WmRect;
typedef struct WmTab { int id; char *name; WmNode *root; WmNode *active; } WmTab;
typedef struct WmWs   { int id; char *name; char *project; /* git root or NULL */
                        WmTab **tabs; int ntab, ctab; } WmWs;
```

- Workspace = named container of tabs; tab = one root pane tree; leaf = one pane (one PTY/`Term`). Nested splits arbitrary-depth binary trees.
- Layout `wmrects(node, rect, out, n)`: `h` split → floor `(w - panegap) * ratio` for `a`, remainder for `b`, `panegap` px gutter; leaf emits its rect. cols/rows per pane = `rect.w / win.cw`, `rect.h / win.ch` (floor; slack = background).
- **Fast path:** exactly one leaf filling content area ⇒ `wmrects` emits full content rect, `draw()` takes current single-pane code path (no offset/clip) — byte-identical Feature A behavior/cost.
- Operations: `wmsplit(dir)`, `wmclose(leaf)` (promote sibling), `wmratio(leaf, delta)` (clamped 0.1–0.9, reflow), `wmequalize(tab)`, `wmactivate(pane)` (set active leaf, `stsetpane`, `tresize`+`ttyresize` if stale, `tfulldirt` all visible, retitle).
- Hidden panes keep last cols/rows (`stale=1`); resized on first show. Window resize/zoom → `wmresize(win.w, win.h)`: recompute rects, `xresize` once, then per visible pane `tresize`+`ttyresize`.
- Limits: `wmprofiles[].maxpanes` enforced at `wmsplit`/`term new`.

**Phase 3 — Event loop & PTY multiplexing (`x.c run()`, `st.c`).**
`run()` builds `fd_set` from `xfd` + every live pane `cmdfd` + IPC listen fd (Phase 6); `pselect(maxfd+1, ...)` — no busy-wait, no extra timers (idle CPU unchanged). Readiness dispatch: for each pane fd set → `stsetpane(p); ttyread();` → restore `curp` to active afterward. Background TUIs keep parsing so output never blocks. `ttywriteraw` backpressure unchanged (input flows only to active pane). Latency loop unchanged: any ready pane fd or X event triggers same `minlatency/maxlatency` draw decision; IPC activity sets same wake flag.

**Phase 4 — Multi-pane drawing & input routing (`st.c draw()`, `x.c`).**
`draw()` keeps `if (xsyncdefer()) return;` first (Feature A). Then enumerate visible leaves from `wm.c` rects; per visible pane — `stsetpane(p)` (no selection clear), set draw origin, clip to rect, existing `drawregion`/`xdrawcursor` path; draw gutters (1 px `panegap`, `defaultbg`/`defaultfg`); overlay if active; `xfinishdraw()` once; restore `curp` to active.

New x.c state: `static int drawox, drawoy;` + clip rect, applied at pixel-math sites (`xdrawglyphfontspecs` :1374/:1515, `xdrawcursor` :1707-1741, `xximspot` :1840, `evcol/evrow` :361/:369 → active-pane origin). Clip via `XftDrawSetClip` + `XSetClip`, reset to `None` after each pane — wide glyphs crossing pane edge cut, never bleed.

Input: `kpress` gains one call **before** shortcut loop: `if (wmkey(e)) return;` — `wmkey` consumes only when (a) configured entry key matches, or (b) wm interaction mode active; otherwise returns 0 and Feature A path runs byte-identically. Mouse: `bpress` hit-tests `wmatpoint(x, y)` — click-to-focus (explicit click only); clicks inside active pane behave exactly as today.

**Phase 5 — Interaction mode, quick-switch overlay, rename (`wm.c`, `x.c`).**
State machine in `wm.c`: `WM_OFF → WM_MENU → (WM_RENAME | WM_QUICK)`; static flag, no `win.h` change.

Entry key: configurable `wm_entry`/`wm_entrykey` in `config.def.h` (default `ControlMask|ShiftMask` + `XK_space` — present in no existing `shortcuts[]` row config.def.h:258-297; explicitly not Super+Space; unsettable/empty ⇒ IPC-only). While `WM_OFF`, `wmkey` returns 0 for every key.

Menu keys (in-mode only): `j/k`/`Tab`/`S-Tab` move selection, `1-9` jump, `Enter` activate, `Esc` exit, `n/p` next/previous terminal across **all workspaces**, `s`/`v` split, `x` close, `r` rename, `w` workspace ops, `t` tab ops, `q` quit confirm.

Overlay `WmOverlay { kind, sel, buf[128], buflen; }` rendered by `xdrawoverlay()` in x.c (temporary `Glyph` line via existing `xmakeglyphfontspecs`/`xdrawglyphfontspecs` into centered panel: `defaultbg` fill, `defaultfg` text, `ATTR_REVERSE` selected row). Rows: `[ws] tab# pane# — title — cwd`, grouped under project headers when ≥2 distinct projects. **No reserved screen space:** panel floats; on exit `tfulldirt` all visible panes restores pixels exactly.

Rename (`WM_RENAME`): capture printable + Backspace into `buf`; `Enter` commits (`strdup` onto name), `Esc` cancels; overlay shows live buffer.

**Phase 6 — Session persistence (`session.c`/`session.h`, SQLite).**
Opened lazily **only when** `wm.session.enabled && profile.persist`. Lite profile or `USE_SQLITE=0` ⇒ socket returns `ERR`, no DB file touched. Path: `$XDG_STATE_HOME/st/st.sqlite3` (fallback `~/.local/state/st/`).

```sql
CREATE TABLE IF NOT EXISTS sessions (
  id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE,
  created_at INTEGER NOT NULL, last_active INTEGER NOT NULL);
CREATE TABLE IF NOT EXISTS workspaces (
  id INTEGER PRIMARY KEY, session_id INTEGER NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
  pos INTEGER NOT NULL, name TEXT NOT NULL, project TEXT,
  created_at INTEGER NOT NULL, last_active INTEGER NOT NULL);
CREATE TABLE IF NOT EXISTS tabs (
  id INTEGER PRIMARY KEY, workspace_id INTEGER NOT NULL REFERENCES workspaces(id) ON DELETE CASCADE,
  pos INTEGER NOT NULL, name TEXT, active_pane INTEGER, last_active INTEGER NOT NULL);
CREATE TABLE IF NOT EXISTS panes (
  id INTEGER PRIMARY KEY, tab_id INTEGER NOT NULL REFERENCES tabs(id) ON DELETE CASCADE,
  parent INTEGER REFERENCES panes(id) ON DELETE CASCADE,
  slot INTEGER NOT NULL DEFAULT 0, split TEXT NOT NULL DEFAULT 'leaf',
  ratio REAL NOT NULL DEFAULT 0.5, leaf INTEGER NOT NULL DEFAULT 1,
  cwd TEXT, title TEXT, cmd TEXT, last_active INTEGER NOT NULL);
CREATE INDEX IF NOT EXISTS idx_ws_s ON workspaces(session_id);
CREATE INDEX IF NOT EXISTS idx_t_ws  ON tabs(workspace_id);
CREATE INDEX IF NOT EXISTS idx_p_tab ON panes(tab_id);
```

Internal nodes are `leaf=0` rows (children via `parent`+`slot` ordered) — reconstructs binary tree exactly; leaf rows carry cwd/title/cmd.

Write policy: structural changes debounced 500 ms (single `wm.dirty` flag drained from idle branch of `run()` — never blocks input); title/cwd updates and clean shutdown/X-close (`wmflushsession()`) force flush. Crash loses ≤500 ms metadata (documented; PTY contents never persisted).

Restore: `st -R [name]` (ARGBEGIN case; name omitted ⇒ most-recent by `last_active`) — `wminit` loads tree, creates panes with stored cwd/cmd (`ttynewpane` child `chdir`s), spawns shells, normal startup. cwd read at save time from `/proc/<pid>/cwd` (reuse `getcwd_by_pid`, free its `realpath` result — existing leak fixed where touched).

**Phase 7 — IPC server for stctl (`ipc.c`/`ipc.h`).**
Socket: `$XDG_RUNTIME_DIR/st/<pid>.sock` (fallback `/tmp/st-$UID/`), `chmod 0600`, best-effort `latest` symlink; bound non-blocking, accepted from same `pselect` loop in `run()` — no thread, no daemon.

Line protocol (UTF-8, one request per line):
```
→ verb [arg]...\n
← OK\n <TSV data lines>...\n.\n  |  ERR <CODE> <message>\n
```

Command surface (Feature D implements client against exactly this):
- `ping` / `info` (pid, profile, active ws/tab, counts, socket path)
- `ws list | ws new [name] | ws switch <id|name|±1> | ws rename <id|name> <new> | ws close <id|name>`
- `tab list [ws] | tab new | tab switch <n> | tab rename <n> <new> | tab close <n>`
- `term list | term new [--cwd path] [-- cmd...] | term focus <id> | term kill <id>`
- `pane split h|v | pane close | pane focus h|j|k|l | pane ratio ±0.05 | pane equalize`
- `session save [name] | session restore [name] | session list`
- `wm enter | wm exit` (drive interaction mode programmatically)

Handlers call same `wm.c` functions as keybindings (single code path); replies synchronous (O(µs)); malformed input → `ERR 400`.

**Phase 8 — Profiles, TOML-friendly config, project grouping.**
```c
typedef struct { const char *name; int maxpanes; int persist; int ipc; int mousefocus; } WmProfile;
static WmProfile wmprofiles[] = {
	{ "lite",       4, 0, 1, 0 },
	{ "balanced",   8, 1, 1, 1 },
	{ "performance",16,1, 1, 1 },
};
static int wmprofile = 1;
static unsigned int wm_entry = ControlMask|ShiftMask;
static KeySym wm_entrykey = XK_space;
static int panegap = 1;
static float wm_ratio = 0.5;
static char wm_session_path[PATH_MAX];
static char wm_restore[16];   /* "off" | "last" | "<name>" */
static int wm_project_git = 1;
```

Grouped under `/* [wm] ... */` comment block whose field names match future TOML keys (`[wm] profile/panegap/entry_key`, `[wm.session] enabled/path/auto_restore`) — parser arrives later; structs are the contract. Project grouping: on `ws new`, if `wm_project_git`, walk parents of active pane's cwd for `.git` and store root as `workspaces.project`; overlay groups and `ws switch project:<path>` (IPC) use it.

**Phase 9 — Process-aware polish.** Pane titles: `xsettitle` (x.c:1770) additionally calls `wmtitle(curp, s)` so OSC 0/2 lands on active pane; `resettitle` clears (fallback: `basename(cwd)`, else shell). Window title synthesizes `"[ws] tab — pane title"` on every switch (existing `xsettitle`). cwd refresh on: overlay open, session save, `term list`.

## 5. Interfaces & Dependencies

- **New files/symbols:** `wm.c`/`wm.h` (`wminit`, `wmresize`, `wmkey`, `wmrects`/visible-pane iterator, `wmsplit/wmclose/wmratio/wmequalize`, `wmactivate`, `wmatpoint`, `wmtitle`, `wmchildexited`, `wmflushsession`, `wmprofile` accessors), `session.c`/`session.h` (`session_open/save/restore/list`), `ipc.c`/`ipc.h` (`ipcstart`, `ipcserve`), `x.c`: `xdrawoverlay`, draw-origin/clip setters; `st.c`: `stsetpane`, `ttynewpane` (replaces direct `ttynew` use from `main()`), moved `Term`/`Selection`/`TCursor`/`HISTSIZE` now in `st.h`.
- **New config (`config.def.h`):** `wmprofiles[]`, `wmprofile`, `wm_entry`/`wm_entrykey`, `panegap`, `wm_ratio`, `wm_session_path`, `wm_restore`, `wm_project_git` — non-static where `wm.c`/`session.c` read them (only `x.c` includes `config.h`; wm-facing knobs through `extern` in `st.h` or accessors).
- **Dependencies:** + `libsqlite3` (pkg-config `sqlite3`, verified 3.54.1) behind `USE_SQLITE ?= 1` in `config.mk` (`LIBS += -lsqlite3`, `STCPPFLAGS += -DUSE_SQLITE=1`; `make USE_SQLITE=0` compiles `session.c` to `ERR 501` stubs — suckless opt-out). No other new libraries; no GPU; no daemon.
- **Explicit non-changes:** `csihandle`/`tputc`/`strhandle`/`csiparse`/`tsetmode` untouched; Feature A's `syncupdate`/`xsyncdefer`/`xgetmode`/DECRQM/OSC-query paths untouched (`draw()` entry gains pane loop *after* defer check); `Glyph` layout unchanged; existing `shortcuts[]` rows untouched; `normalMode.c` not added to `SRC`; `st.info` unchanged.
- **Cross-section dependencies:** Feature A merged first (Phase 0 gate); Feature D consumes §4 Phase 7 protocol verbatim; Feature C+ (TOML parser) consumes Phase 8 structs; shell-integration (later) can replace `/proc` cwd reads inside `session.c` only.

## 6. Implementation Tasks

| # | Task | Files | Expected behavior | Depends on |
|---|------|-------|-------------------|------------|
| 0 | Feature A gate: `syncupdate`/`xsyncdefer`/`#ifndef HISTSIZE`/`tests/` present; `make test` green | — (verify) | Baseline recorded; abort & land Feature A first if absent | — |
| 1 | Move `Term`/`Selection`/`TCursor` typedefs + `HISTSIZE` guard to `st.h` | `st.h`, `st.c` | Compiles; zero behavior change | 0 |
| 2 | Per-pane state: `curp` + macros; per-pane `rbuf`; `stsetpane`; `ttynewpane(cwd)`; multi-child `sigchld`→`wmchildexited` with single-leaf legacy exit parity | `st.c`, `st.h`, `wm.h` | Single-pane st byte-identical (vt-smoke green); `st -e sh -c 'exit 42'` exits 42; no zombies | 1 |
| 3 | `wm.c` core: pane/tab/workspace structs, binary tree, `wmrects` layout + `panegap`, split/close/ratio/equalize, single-leaf fast path; `wminit` wired into `main()` | `wm.c`, `wm.h`, `x.c` (`main`) | Default boot = 1 ws/1 tab/1 leaf ≡ baseline; programmatic splits tile correctly | 2 |
| 4 | `run()` multi-fd `pselect`: all pane fds + per-fd `stsetpane`→`ttyread`→restore; wake flag for non-X redraws | `x.c` (`run`) | Background pane TUI (`top` in hidden tab) keeps running, never blocks; idle CPU unchanged | 3 |
| 5 | Multi-pane `draw()`: visible-pane loop, x.c draw origin + Xft/GC clip at :1374/:1515/:1650-1741/:1840, gutter fill, single-pane fast path; keep `xsyncdefer()` first | `st.c` (`draw`), `x.c` | Nested splits render with no bleed; Feature A sync-update still defers whole frame | 3 |
| 6 | Input routing: `evcol/evrow` active-pane origin; `bpress` hit-test click-to-focus; mouse report/selection pane-local | `x.c` (:361/:369, `bpress`/`bmotion`) | Selection & `vim` mouse mode confined to clicked/focused pane; no focus-follows-mouse | 5 |
| 7 | WM interaction mode: `wmkey` hook before shortcut loop, entry key config, menu key dispatch, mode flag | `wm.c`, `x.c` (`kpress`), `config.def.h` | Mode off ⇒ `wmkey` returns 0 for every key (zero interception); entry key configurable/unsettable; never Super+Space | 3 |
| 8 | Quick-switch overlay: `xdrawoverlay` (temporary Glyph line via existing Xft path), full-cycle list across workspaces, project grouping, Esc/Enter; rename substate (buffer input) | `wm.c`, `x.c` | Transient panel, zero reserved pixels, exact restore on close; rename persists to tab/workspace names | 7 |
| 9 | Titles & focus plumbing: `xsettitle`→`wmtitle(curp,…)`, `resettitle`→cwd fallback, window title synthesis on switch | `x.c` (:1770), `st.c`, `wm.c` | OSC title lands on owning pane; switching retitles window | 5 |
| 10 | Session persistence: schema, lazy open, debounced save drained in `run()` idle branch, `st -R`, restore spawns cwd'd PTYs, `getcwd_by_pid` leak fixed at use sites | `session.c`, `session.h`, `config.mk`, `x.c` (`main`/`run`), `Makefile` | Save→quit→`st -R` reproduces ws/tab/pane tree + cwd + titles; Lite/`USE_SQLITE=0` ⇒ no DB touch | 3, 4 |
| 11 | IPC server: socket bind 0600 + `latest` symlink, non-blocking accept in `pselect`, line protocol, handlers → `wm.c` calls | `ipc.c`, `ipc.h`, `x.c` (`run`), `Makefile` | Every §4 Phase 7 verb works over `$XDG_RUNTIME_DIR/st/<pid>.sock`; `ERR` on malformed; socket removed on exit | 3, 7 |
| 12 | Profiles + TOML-mapped config block + git-root project detection | `config.def.h`, `wm.c`, `st.h` | `wmprofile=0` caps 4 panes, persistence off, no DB; project labels populate on `ws new` | 3, 10 |
| 13 | Process-aware: dead-pane auto-close (siblings) / legacy exit (last), cwd refresh on overlay/save/list, `[exited]` marker in overlay | `wm.c`, `st.c` (`sigchld` path) | Kill one shell ⇒ leaf closes, others survive; `ps` shows no zombies; last pane ⇒ exit status preserved | 4, 8 |
| 14 | Tests + perf: `tests/wm-smoke.sh` (python3 IPC client + Xvfb), extend `tests/perf.sh` (switch latency, RSS @1/4/8 panes), ASAN scenario | new `tests/*`, `Makefile` | §7 checklist automatable items green; numbers captured vs §8 | 5-11 |

## 7. Validation Checklist (ordered, measurable)

1. `make clean && make` → **0 warnings**; `./st -e true` exits 0; `make USE_SQLITE=0` also builds.
2. Feature A regression: `make test` (vt-smoke) green; `syncupdate` still ships off; DECRQM/OSC-query assertions pass.
3. Single-pane parity: selection/copy/paste, scrollback, zoom, `st -e`, `-A/-f/-g`, `st-copyout`, `vim`/`htop`/`tmux` behave exactly as Feature A (fast path taken).
4. Splits: entry key → `s`/`v` splits; both shells independent — `pwd` differs after `cd`; window resize re-tiles both; nested split to 3+ leaves; `x` closes middle leaf → sibling promoted, ratios valid (≥0.1).
5. Tabs: create 3, rename each, switch — background tab's `top` CPU keeps climbing (never paused); content pixel-identical on return.
6. Workspaces: create/rename/switch across ≥3 workspaces; key→`XFlush` latency logged; window title updates each switch.
7. Quick switch: overlay lists every terminal across workspaces with cwd/title, grouped by project when ≥2 projects; Enter jumps; Esc restores screen byte-exactly (no residue, no reserved space — measure via `xwd` before/after or screenshot diff).
8. Key ownership: with `vim` focused and mode off, **every** key reaches `vim` (no wm interception) — verify by unsetting entry key binding and confirming existing `shortcuts[]` rows still fire.
9. Session: `wmprofile=balanced`, build 2ws/3tabs/splits, `session save t1`, quit, `st -R t1` → same tree, `pwd` matches stored cwds, titles restored; Lite → no `st.sqlite3` created/opened.
10. IPC: python3 client exercises all verbs (§4 Phase 7) → `OK` with expected TSV; unknown verb → `ERR 400`; `ls -l` shows `0600`; concurrent `ping` during `cat` flood doesn't drop bytes.
11. Process-aware: `kill <shell-pid>` in a 2-pane tab → leaf closes, sibling survives; `pgrep -P <st-pid>` empty after (no zombies); kill last pane → st exits with child's status (parity).
12. Perf: `tests/perf.sh` extended — startup, idle CPU, RSS @1/4/8 panes, 100-switch p95 latency vs §8 targets.
13. ASAN/UBSAN: scenario loop (split/close/switch/save/restore/IPC ×50) → zero findings; `HISTSIZE=64` build still sane.
14. Flag audit: `-l`, `-o`, `-w` (embed), `-e`, `-R` all behave; `newterm` (`TERMMOD+Return`) unchanged.

## 8. Acceptance Criteria / Performance Targets

- **Startup:** single-pane `./st -e true` ≤ **100 ms** warm / **150 ms** cold (Feature A target; wm init ≤ +5 ms); restore-of-tiny-session ≤ **250 ms** (SQLite open + 1 spawn).
- **Switch latency:** workspace/tab/pane switch keypress → frame submitted (`XFlush`) **< 16 ms** p95 over 100 consecutive switches @4 visible panes (instrument with `clock_gettime` around handler+draw under `-DWM_STATS`).
- **Idle CPU:** unchanged from Feature A — ≤ **0.5 %** avg over 10 s with 4 idle panes (no wm timers; `pselect` blocks).
- **Memory:** ≤ **30 MB** base + ≤ **3.5 MB per live pane** @80×24, `HISTSIZE=2000`; Lite profile (≤4 panes) ≤ **45 MB** VmRSS; Performance profile (≤16 panes) ≈ **86 MB** worst case documented.
- **Throughput:** background-pane output ≥ **10 MB/s** parse without stalling active pane input; input latency ≤ **5 ms**.
- **Persistence:** DB bytes written only on debounced structural change; Lite profile performs **zero** SQLite syscalls.
- **Scope guard:** no GPU APIs, no daemon, no threads, no global shortcuts, no default binding conflicting with `shortcuts[]`, no Super+Space, `normalMode.c` absent from `SRC`, VT parser diff empty.

## 9. Risks & Open Questions

1. **Feature A not visible in working tree at plan time** (no `syncupdate`, bare `HISTSIZE`, no `tests/`; only `AGENTS.md`+`plans/` untracked). Phase 0 gate mandatory — if Feature A lands elsewhere, re-verify line numbers before editing.
2. **Macro-mediated globals** (`#define term (curp->term)` etc.): highest-leverage, highest-blast-radius change. Mitigation: token audit, task 2 isolated with vt-smoke as parity gate before any wm work; revert point tagged.
3. **`Term` move to `st.h`** vs Feature A "no struct changes" — location move, not layout change; reconcile before proceeding if Feature A landed differently.
4. **Per-pane `ttyread` buffer** — UTF-8 carry must never mix streams; buffer lives in `WmPane`, swapped with `curp`; covered by ASAN scenario with interleaved output.
5. **Clip correctness** — Xft clip vs GC clip for backgrounds, wide glyphs, cursor at pane edges; validated by visual checklist item 4 + ASAN (no OOB) and screenshot-diff bleed check.
6. **Hidden-pane staleness** — zoom/font change or window resize while hidden; `stale` flag + resize-on-show is contract. Open: should hidden panes be eagerly resized on `wmresize` instead (cost: `tresize` for non-visible panes)?
7. **SIGCHLD semantics change** — single-leaf parity must be exact (exit codes/signals); match `die()`/exit wording to current behavior during task 2.
8. **Debounced persistence vs crash** — ≤500 ms metadata loss accepted; PTY contents never persisted (spec-compliant; document in `st.1`).
9. **Entry-key choice** — proposed default `Ctrl-Shift-Space` (unused in `shortcuts[]`, not Super+Space). Open: ship with **no default binding** instead (IPC-only until configured) for absolute conservatism.
10. **`FD_SETSIZE`/profile caps** — 16 panes + X + IPC ≈ 19 fds, safe; enforce `maxpanes` hard.
11. **`getcwd_by_pid` realpath leak** (st.c:1107) — fix only call sites we touch; full audit out of scope.
12. **Overlay text vs tiny windows** — truncate rows to panel width; `panegap=0` allowed.

## 10. Handoff Instructions

1. **Gate first (Phase 0):** `make clean && make && make test`; grep for `syncupdate`/`xsyncdefer`/`#ifndef HISTSIZE`. If absent, stop and land Feature A before starting. Commit baseline separately.
2. **Execute tasks 0→14 in table order.** Hard dependencies: 1→2→3→{4,5}; 5→6,9; 3→{7,10,11,12}; 7→8→13; 14 last. Tasks 4 and 5 may proceed in parallel after 3.
3. **Edit map:** singleton/PTY lifecycle (`curp`, macros, `ttynewpane`, `sigchld`, `ttyread` buffer) → `st.c` + `st.h` only. Tree/layout/mode/overlay state/project → `wm.c`/`wm.h`. Draw offsets/clip/overlay text/`kpress` hook/`evcol`/`run()` fd loop/`main()` init order → `x.c`. SQLite → `session.c`. Socket server → `ipc.c`. Knobs → `config.def.h` (+ `extern` decls in `st.h`). Build flags → `config.mk` (`USE_SQLITE`, `-lsqlite3`) and `Makefile` `SRC += wm.c session.c ipc.c`.
4. **Do not:** modify `csihandle`/`tputc`/`strhandle`/`csiparse`/`tsetmode`; change `Glyph` layout or existing `shortcuts[]` rows; add `normalMode.c` to `SRC`; add threads/daemons/GPU; hardcode Super+Space or any global grab; touch `hb.c`/`boxdraw*.c`/`st.info`; enable persistence under Lite; block event loop on SQLite or IPC I/O; break Feature A's `xsyncdefer()`-first contract in `draw()`.
5. **Verify in order:** checklist §7 items 1→14; ASAN scenario; compare perf numbers to §8; confirm `make USE_SQLITE=0` build; confirm no default binding collides with `shortcuts[]` and mode-off interception is provably zero.
6. **Report back:** warning-free build proof, vt-smoke regression output, parity confirmation (task 2 gate), switch-latency/RSS/idle numbers, IPC verb table with sample `stctl`-shaped exchanges for Feature D, SQLite schema as built, profile budget table, confirmation `normalMode.c` and VT parser paths untouched, and deviations from §9 (especially entry-key default decision).