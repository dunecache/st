# Implementation Plan: Feature B Remaining Gaps

Status: revised after audit (round 2)
Owner area: Feature B (Terminal Workspace Management) - `wm.c`, `wm.h`, `session.c`,
`session.h`, `ipc.c`, `x.c`, `st.c`, `config.def.h`, `Makefile`, `default.nix`, `st.1`,
`tests/`.

## 1. Objective

Close the gaps left after the Feature B review (PR #9). Feature B already has: one
workspace (`defaultws`), per-tab pane trees, splits/close/ratio/equalize, session
save/restore over SQLite, a Unix-socket IPC server, profiles, and an interaction
overlay. The remaining gaps are correctness, completeness and resource-safety
issues. Goal state: multiple workspaces first-class; persistence gated by config and
profile; state flushed on a clean shutdown; complete quick-switch overlay; full IPC
verb surface; background panes keep being read; `st -R` takes an optional name; a
single-pane fast draw path; and closed panes free their owned memory.

## 2. Scope

In scope: G1-G12 below. Out of scope (unchanged from Feature B): TOML parser,
`stctl` client (Feature D), Wayland/GPU, threads, global shortcuts, shell OSC 7/133,
`normalMode.c`.

## 3. Constraints and conventions

- suckless C style: C99, tabs, short functions, `static` helpers, comments only for
  "why".
- No new libraries beyond X11/FreeType/Harfbuzz/Glib/Gd/SQLite. SQLite stays optional
  via `USE_SQLITE` (default 1).
- `config.def.h` holds defaults; `config.h` is user-local and never committed.
- Every change builds with `make` and passes `make test`
  (`tests/vt-smoke.sh`, `tests/wm-smoke.sh`, `tests/sidebar-smoke.sh`).
- Single code path: keys, IPC and palette all call the same `wm.c` functions.

## 4. Foundational definitions (G0 - resolve before G1/G4)

- **Identifiers vs positions.** `WmPane` has no id. Rules to adopt and document:
  IPC addresses workspaces and tabs by *id* (`WmWs.id`, `WmTab.id`, both monotonic
  from `wmnextid`), and panes by *position within the active tab* (0-based,
  left-to-right, as `wmleaves` returns them). `wmtabactivate(int ws, int tab)` is
  corrected to take `ws` id and `tab` id (currently mixes ws id with tab position,
  wm.c:997); update both callers - `wm.c:555` (passes a position) and
  `sidebar.c:206` (passes a tab id). Define `tab switch <n>` in IPC as the tab *id*.
  Define cross-workspace behaviour: if `ws != cws`, `wmtabactivate` first switches
  to that workspace (`cws`), then activates the tab - otherwise `wmactivate`
  writes into the wrong tab's `active` (wm.c:1064).
- **Accessor.** Do not add `curws()`; reuse the existing `wmactivewsp()` (wm.h:63)
  and add `wmactivewsindex()`. Internally keep `static WmWs **wss; static int nws,
  cws;` and `wmactivewsp()` returns `wss[cws]`.
- **Stable selection targets.** The quick-switch selection stores `WmPane *`
  (resolved to ws/tab at activation), never positional tuples that go stale.

## 5. Work items

### G1 - Multiple workspaces first-class
Current: `static WmWs *defaultws;` (wm.c:13) is the only workspace;
`wmwsactivate` rejects other ids (wm.c:989); `ws switch` errors; nothing creates.

Steps:
1. Workspace table: `static WmWs **wss; static int nws, cws;`. `wmactivewsp()`
   returns `wss[cws]`. Replace `defaultws` with `wmactivewsp()` at all ~60 sites
   (one commit; build after each file). Most are mechanical, but these are
   **semantic** and need a decision per site: `wmtabrename` searches only the
   current ws (wm.c:1012 -> search all ws), `wmwsrename` compares its id
   (wm.c:1026 -> match across `wss[]`), `wmupdateproject` writes the current ws's
   project (wm.c:126 -> correct as-is once it uses `wmactivewsp()`).
2. `wmwsnew(void)`: allocate a `WmWs`, one tab via `wmnewtab()`, **set `cws` to the
   new workspace before** spawning, then **spawn a shell** for its pane exactly as
   `tab new` does (stsetpane/tnew/ttynewpane/wmactivate, wm.c:540-547) - `wmnewtab`
   alone leaves `cmdfd == -1`. Setting `cws` first matters: `wmactivate` writes
   `curtab()->active` (wm.c:1064), which would otherwise corrupt the old
   workspace's tab.
3. `wmwsclose(int id)`: refuse if `nws == 1`. For the target workspace, tear down
   **every tab**: for each tab, close each leaf's pty (`close(pane->cmdfd)` if >= 0)
   then free the tree directly (`freeleaf(tab->root)`, which calls `tfree` per pane,
   G11) - do not rely on `wmclose`, which refuses the last leaf (wm.c:930-933) and
   would leak the fd. If closing the current ws, `cws` moves to a neighbour and
   `wmactivate`s it. Also free the workspace container: each tab's `name` and
   `tabs` array and struct, then the workspace's `name`/`project`/`tabs` and the
   `WmWs` itself, and compact `wss[]` (decrement `cws` if the removed index is
   below it; activate the neighbour before freeing).
4. `wmwsactivate(id)`: find index, `cws = idx`, `wmactivate(wmactivewsp()->tabs[..]->active->pane)`.
5. IPC `ws` block: `list` (all, `id\tname[\tactive]`), `new`, `switch <id>`,
   `rename <id> <name>`, `close <id>` (validate id, `ERR 400` otherwise).
6. `wminit()` creates the first workspace **without spawning a shell**: `wminit`
   runs before `xinit`, and `run()` itself spawns the first pane
   (`ttynewpane(wmactivepane(), ...)`, x.c:2421) honouring `-e`/`-l`. Keep
   `wmwsnew(int spawn)` or a `wmwsnewquiet()` so IPC `ws new` spawns but `wminit`
   does not; in `run()`, skip the initial `ttynewpane` when the active pane already
   has `cmdfd >= 0`.

### G2 - Persistence gating and DB path
Current: `main()` opens the DB only under `-R` at a hardcoded path (x.c:2797-2808);
the knobs (`wm_session_enabled`, `wmprofiles[].persist`, `wm_session_path`,
`wm_restore`) are unread.
Steps:
1. `int wmsessionenabled(void)`: `wm_session_enabled &&
   wmprofiles[wmprofile].persist && session_available()`.
2. `const char *wmsessionpath(void)`: `wm_session_path` if set, else
   `$XDG_STATE_HOME/st/st.sqlite3`, else `$HOME/.local/state/st/st.sqlite3`.
3. **Create the parent directory** (`mkdir -p`, mode 0700) before `sqlite3_open`,
   else `SQLITE_CANTOPEN`.
4. **Restore after `tnew`/`xinit`**, not before: today `wmrestore` runs before
   `tnew(cols, rows)` (x.c:2809), which resets the active pane's `Term` in `tnew`
   (st.c:1052-1072) and discards the restored buffer. Move the open+restore block to
   after `xinit`, and skip the initial `tnew` when a session was restored.
5. Decide restore source: `opt_restore` overrides `wm_restore`; `"off"` disables;
   `"last"` restores the most recent; any other string is a session name.
6. The first `ttynewpane` in `run()` (x.c:2421) passes `cwd = NULL`, so a restored
   active pane starts in `$HOME` instead of its saved cwd; pass the active pane's
   restored `cwd` when present.

### G3 - Debounced autosave and clean-shutdown flush
Current: only IPC `session save` writes.
Steps:
1. `static int wmdirty; static struct timespec wmdirtyts;` + `void wmmarkdirty(void)`
   (sets both). Mark on: `wmsplit`, `wmclose`, `wmratio`, `wmequalize`,
   `wmtabactivate`, `wmwsactivate`, `wmwsnew`, `wmwsclose`, `wmtabrename`,
   `wmwsrename`.
2. **Fold the deadline into the `pselect` timeout** (x.c:2452-2456). When
   `wmdirty && wmsessionenabled()`, compute `remain = 500 - elapsed_ms` and take
   the minimum with the existing `timeout` (treat `timeout == -1` as "use remain").
   When `remain <= 0`, call `wmflushsession()` after `pselect` returns. Without
   this the loop blocks forever at `timeout = -1` and never fires.
3. `void wmflushsession(void)`: if dirty and enabled, `wmsave(wmsessionname())`
   then clear. `wmsessionname()` returns the session being restored - the active
   `opt_restore`/`wm_restore` name - defaulting to `"default"`. Plumb it: `x.c`
   owns `opt_restore` (static, x.c:273), so expose the resolved name via a
   `wmsetsessionname(const char *)` called from `main()`, or a `extern char
   *wmsessionname_g` global set by main.
4. **Shutdown without signal-unsafe work:** install a `SIGTERM`/`SIGHUP` handler
   that writes one byte to a self-pipe whose read end is in the `pselect` set;
   on wake, `wmflushsession()` then exit. `atexit` is not used (it does not run on
   SIGTERM and running SQLite from a signal handler is unsafe). Register
   `sqlite3_close` via `atexit` *after* registering nothing else, so it runs after
   the final flush which happens before `exit()`.

### G4 - Quick-switch overlay
Steps:
1. `wmoverlaylines`: `WM_MENU` = active tab leaves (current). `WM_QUICK` = for
   each workspace a header `ws name (project)`, then each tab name and its leaves;
   store the resolved `WmPane *` per row in a parallel array.
2. Enter via IPC `wm quick` (no default key). Enter on a row -> resolve that
   pane's ws/tab, `wmwsactivate`, `wmtabactivate`, `wmpaneactivate`.

### G5 - Missing IPC verbs
Add `term list` (id/position + title per leaf), `term new` (splits the active pane
horizontally, same as `wmsplit(active, 'h')`), `term focus <n>`
(`wmpaneactivate`), `term kill <n>` (`wmclose` that leaf if it has a parent, else
`ERR 409`). `ws` verbs are in G1.

### G6 - `st -R` optional name
`ARGF` returns NULL both when `-R` is absent and when `-R` has no argument
(arg.h:44-48), and consumes the next argv unconditionally.
Steps:
1. Add `static int restore_requested;` set when `-R` is seen.
2. Do **not** use `ARGF()` for `-R`: handle it manually so the next argv is only
   consumed when it is a real name. After `case 'R':`, inspect `argv[1]`: if it
   exists and `argv[1][0] != '-'`, `opt_restore = *(++argv), argc--;`; otherwise
   `opt_restore = NULL` (restore latest). Also accept the inline form `-Rname`
   (`argv[0][2]`), and set `brk_ = 1` when consuming inline chars (as `ARGF` does,
   arg.h:44-48) so `-Rfoo` does not re-parse `foo` as further options. Keep
   `restore_requested = 1` either way.
3. `wm_restore == "last"` also maps to latest.
4. `session_restorelatest(SessionRow **, int *)` in `session.c`: run
   `SELECT name FROM sessions ORDER BY last_active DESC LIMIT 1` (the pane query
   joins rows, so `LIMIT 1` there would return one *pane*, not one session), then
   call the existing by-name `session_restore` with that name.
5. Update `usage()` and `st.1` for `-R [name]`.

### G7 - Single-pane fast path
Current: `draw()` (st.c:2891) always loops with origin/clip.
Steps: factor the loop body into `drawpane(WmPane *pane, WmRect r, int active,
int clipped)`. In `draw()`, if `n == 1`, call it with `clipped = 0` (no
`xsetdraworigin`/`xsetdrawclip`), restoring the pre-Feature-B single-pane path.
Re-run VT smoke to confirm identical output.

### G8 - SQLite dependency decision
Not code: SQLite is merged and gated. But `default.nix`/`flake.nix` lack sqlite3
while `USE_SQLITE` defaults to 1, so the Nix build breaks. Add `sqlite` to the Nix
build inputs (or pass `USE_SQLITE=0`), and note the dependency + `make USE_SQLITE=0`
in AGENTS.md. Verify `USE_SQLITE=0` builds and links.

### G9 - `tab list [ws]` honours its argument
Split from G1 because listing a non-current workspace needs the workspace table.
Parse the optional `ws` id; list that workspace's tabs (read-only) or `ERR 400` if
unknown.

### G10 - Background panes are polled
Current: `wmfdset`/`wmfdread` walk only `curtab()` (wm.c:180-250); `wmreapexited`
(wm.c:261), `wmspawnpending` (wm.c:469) and `wmrefreshcwd` (wm.c:419) also assume
the current tab.
Prerequisite: tab-parameterize the helpers that mutate tab state -
`wmclose`, `relayout`, and the leaf walks - to take a `WmTab *` (default
`curtab()`), so polling or closing a background tab cannot corrupt the current one
(`wmclose` writes `curtab()->root`, wm.c:941).
Steps:
1. `wmfdset`/`wmfdread`: iterate every tab of every workspace; for each pane
   `stsetpane(p)` / read / `stsetpane(active)` and set `paneready`.
2. A child exiting in a background tab must be reaped: make `wmreapexited` search
   all tabs (else an EOF fd stays in the fd_set -> busy loop).
3. `wmspawnpending` (wm.c:469) and `wmrefreshcwd` (wm.c:419) must iterate all
   ws/tabs too, or restored background panes never get a pty (stay blank) and
   save stale cwd. Re-run `wmspawnpending` on ws/tab switch.
4. Profile gate: full scan for Balanced/Performance; current workspace only for
   Lite (document the choice).
5. Confirm `ttyread` respects the per-Term ring buffer (`HISTSIZE`) so a chatty
   background pane cannot grow memory without bound.

### G11 - `wmclose` leaks pane memory
Current: `freeleaf` does `free(n->pane)` (wm.c:82) without freeing `pane->title`,
`pane->cwd`, or the `Term` arrays.
Steps: extract a `void tfree(WmPane *p)` from `tnew` (st.c:1052-1066) that
**saves `curp`, sets `curp = p`, frees `term.line[i]`, `term.alt[i]`, `term.line`,
`term.alt`, `term.dirty`, `term.tabs`, and every `term.hist[i]` for `i < HISTSIZE`
(allocated in `tresize`, st.c:2813-2818), then restores `curp`** (same pattern as
`ttynewpane`, st.c:750-760) - there is no existing `tfree`. Also fix `tnew` itself
to free `term.hist[i]` before `tresize` reallocates it: `tnew` runs twice per pane
during restore and currently leaks `HISTSIZE` history lines each time. In
`freeleaf` (which recurses and may run after `wmpane` moved), call `tfree(pane)`,
`free(pane->title)`, `free(pane->cwd)`, then `free(pane)`. Verify with ASan **and
leaks enabled** (LSan suppressions for Xlib/sqlite).

### G12 - Session persistence covers all workspaces/tabs, with correct linkage
Current: `wmflatten` walks only `curtab()` and hardcodes `ws = 0, tab = 0`
(wm.c:319-350); `wmrebuild` replaces only `curtab()->root` (wm.c:398) and leaks the
tree `wminit` created. Parent linkage is inconsistent: `flatnode` stores
`r->pane = i` (row index) and `parent` as that index (wm.c:324), `session_save`
writes it as `panes.parent` (session.c:136), but restore returns DB row ids for
`pane` (session.c:193) and `buildnode` compares `rows[i].parent != rows[idx].pane`
(wm.c:379) - root index 0 never equals a DB id (starts at 1), so any split restores
as one leaf.
Steps:
1. One index space: make row `pane` a dense 0-based position and map it to the DB
   id on save, or store DB ids on both sides. Add a save->restore round-trip test
   that asserts a split tree comes back split.
2. `wmflatten`: iterate `wss[]`, every tab, filling `ws`/`wsname`/`project`/
   `tab`/`tabname` from the real workspace and tab.
3. `wmrebuild`: free the existing workspace/tab trees first, then rebuild every
   ws/tab from the rows (group by ws/tab).
4. Persist the active tab and active pane: `session_save` hardcodes `active_pane 0`
   (session.c:106); write the real one and restore `ctab`/`cws`/`wmpane` from it.
   (Otherwise the G3 dirty-mark on focus is pointless - either do this or drop
   that mark.)
5. Initialise every rebuilt tab's `active` (not just `curtab()->active`,
   wm.c:398-404): a non-current tab with `active == NULL` crashes on the next
   `wmtabactivate` (wm.c:1002).
6. After `wmrebuild` and after `wmspawnpending`, call `relayout()` - otherwise
   non-active restored panes stay 1x1 (`wmrebuild` only `tnew(1,1)`s them,
   wm.c:409-412; `cresize` only resizes `curp`, x.c:774).
7. `wmflatten`'s fixed cap 256 (wm.c:344) now spans all workspaces; grow it
   dynamically or bound it explicitly.
8. Add a multi-workspace save/restore test that asserts pane **geometry** (not
   just tree shape) so a missing relayout is caught.

## 6. Sequencing
1. G0 (foundational ID semantics) and G11 (leak) + G8 (Nix/docs) - isolated.
2. Tab-parameterize `wmclose`/`relayout`/leaf walks (prerequisite for G10).
3. G2 + G3 (persistence gating, autosave, self-pipe shutdown) - `x.c` main/run.
4. G6 (`-R` optional) - small, depends on G2 path resolution.
5. G10 (background polling) - event loop; test with two tabs.
6. G1 (workspaces) - largest; G4, G5(ws), G9 build on it.
7. G12 (multi-ws flatten/rebuild + linkage) - right after G1.
8. G4 (quick-switch), G5 (term verbs).
9. G7 (fast path) - re-run VT smoke.
10. Docs: st.1 for all new verbs, AGENTS.md sqlite note, `default.nix`/`flake.nix`
    sqlite input.

Each step is one commit; each builds and passes `make test`.

## 7. Testing

`tests/wm-smoke.sh` sets only `XDG_RUNTIME_DIR`; with autosave enabled by default
every smoke run would write the developer's real session DB. Set
`XDG_STATE_HOME` (as `tests/asan-smoke.sh` already does) or disable persistence in
**all** test scripts. Profile/session knobs are compile-time globals in config.h,
so they cannot be toggled at runtime: prefer a **test-only build variant** compiled
by the test script (e.g. `make` with an extra `-DST_TEST` and a tiny `config.h`
override) rather than adding product-code env hooks. Add tests:
- ws create/switch/close/rename; `ws list`; `tab list <ws>` for a non-current ws.
- `term new/focus/kill`.
- persistence: with session disabled or Lite profile, assert no DB file appears;
  with Balanced, mutate, let the 500 ms flush fire, restart, restore; assert a
  multi-workspace, multi-pane, split session round-trips (G12) including active
  tab/pane.
- `-R` with no name restores the most recent; `-R -e vim` does not treat `-e` as a
  session name; `-Rname` inline form.
- ws close reaps its children (no zombie, no leaked fd).
- background tab: a child writes a marker file after producing more than the pty
  buffer's worth of output; assert the marker appears (not blocked).
- multi-pane render regression for G7 (extend vt-smoke to 2 panes).
- G11: add an ASan target that builds with `-fsanitize=address` and run
  `tests/asan-smoke.sh` **with leaks enabled** (it currently sets `detect_leaks=0`,
  tests/asan-smoke.sh:24) for the split/close path. It needs an ASan build, so give
  it its own `make asan-test` target rather than folding it into `make test`
  against the normal binary; add LSan suppressions for Xlib/sqlite.

## 8. Risks

- G1 is a large mechanical refactor; keep `wmactivewsp()` as the only accessor and
  build after each file.
- G3 self-pipe + SQLite ordering; never touch SQLite in a signal handler.
- G10 cross-workspace polling can raise idle CPU; gate by profile.
- G2 restore ordering vs `tnew`/`xinit` is easy to get wrong; test restore of a
  multi-pane session explicitly.
- G7 must not change rendering; rely on the VT smoke golden output.
