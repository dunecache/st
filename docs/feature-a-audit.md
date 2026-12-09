# Feature A Phase 4 & 5 audit

This records the verify-only audits required by the Feature A spec and issue #6.
The audits were performed against the working tree that fixes issue #6; no
behavioural defects in these areas were found, so no source changes were needed.
Line references are to the reviewed tree.

## Phase 4 — PTY/shell + Unicode + I/O

### PTY lifecycle and reaping

- Panes are created with `openpty()` and, in the child, the unused master and
  helper descriptors are closed before `setsid()`/`TIOCSCTTY`
  (`st.c:777`, `st.c:785-794`).
- The parent closes the slave and registers `SIGCHLD` (`st.c:808-811`).
- `sigchld()` reaps with `waitpid(-1, WNOHANG)` and distinguishes the active
  pane from background panes (`st.c:693-724`). Background panes are marked
  exited without closing the fd inside the handler; the fd is closed later from
  the event loop, so the interrupted `pselect()` fd set stays valid
  (`wm.c:218-240`, `wm.c:224`). Split/close paths also close descriptors
  (`wm.c:182`, `wm.c:891`).
- Result: PASS (verify-only). No targeted fix required.

### TERM / environment scrubbing

- `execsh()` unsets `COLUMNS`, `LINES`, and `TERMCAP`, then sets `TERM` to
  `termname` and refreshes `LOGNAME`/`USER`/`SHELL`/`HOME` (`st.c:666-673`).
- `tests/vt-smoke.sh` asserts `TERM=st-256color` and that `COLUMNS`/`LINES` are
  not exported to the child (`TERM`, `ENV-no-COLUMNS-LINES`).
- Result: PASS. Covered by automated smoke assertions.

### UTF-8 / wide glyphs

- Wide-character width comes from `wcwidth()` with the box-drawing/braille
  fast path in `boxdraw.c`; the parser stores `ATTR_WDUMMY` cells for wide
  glyphs (`st.c:2604`, `hb.c:66`).
- `tests/vt-smoke.sh` prints CJK + box-drawing glyphs and then verifies the pty
  still answers a CPR query (`WIDE-BOX`).
- Result: PASS. No crash or parser desync observed.

### Ligature / selection interaction

- HarfBuzz shaping segments text at attribute, font, and selection boundaries:
  `hbtransform()` restarts a shaping run when `selected(x + idx, y)` differs
  from the run start (`hb.c:60-77`, `x.c:1558`). A ligature therefore breaks at
  the edge of a selection instead of highlighting a partial glyph.
- Result: PASS (code inspection). No fix required.

### I/O: reads, writes, and resize

- `ttyread()` reads into the pane's remainder buffer and passes completed bytes
  to `twrite()`, keeping an incomplete UTF-8 tail for the next call
  (`st.c:818-846`). A `read()` error is fatal (`die()`; there is no explicit
  `EINTR` branch on the read side). `EOF` (`ret == 0`) closes the master fd,
  marks the pane exited, and stops polling it, so a dead pty cannot spin the
  event loop (`st.c:828-835`; `x.c:2442-2448`).
- `ttywrite()` first resets scroll, then optionally echoes, then applies
  ONLCR-style `\r`→`\r\n` translation when `MODE_CRLF` is set, otherwise writes
  raw bytes (`st.c:848-877`).
- `ttywriteraw()` never blocks blindly on the pty: it `pselect()`s for
  readability and writability, writes in chunks bounded by a 256-byte default
  limit (or the last `ttyread()` yield), and drains input whenever the pty is
  readable (and after a short write below the limit) (`st.c:879-934`). Only
  `pselect()` retries on `EINTR`; a `write()` error, including `EINTR`, goes to
  `die()` (`st.c:899-903`, `st.c:910-911`, `st.c:932-933`).
- Both master-fd directions are blocking (no `O_NONBLOCK`), so `EAGAIN` /
  `EWOULDBLOCK` are not expected on reads or writes.
- Resize is driven from X11, not a `SIGWINCH` handler: `ConfigureNotify` maps to
  `resize()` (`x.c:212`, `x.c:2398-2405`), which calls `cresize()` and finally
  `ttyresize()`, issuing `TIOCSWINSZ` so the kernel raises `SIGWINCH` in the
  child (`x.c:759-777`, `st.c:936-947`). An `EINTR` from `pselect()` is retried
  rather than treated as an error (`x.c:2470-2473`, `st.c:899-903`).
- Result: PASS (code inspection). No fix required.

## Phase 5 — Configurability + input surface

### Font / zoom / alpha

- `zoom()`, `zoomabs()`, and `zoomreset()` reload the font at a new size
  (`x.c:340-372`); `usedfontsize` is tracked and reapplied when the font string
  implies a size (`x.c:1061-1086`).
- `alpha` is clamped to `[0,1]` and applied to the background color/alpha
  channel (`x.c:324-336`, `x.c:851-862`).
- Result: PASS (code inspection). No fix required.

### Mouse encodings

- Supported modes: X10 (9), button (1000), button-motion (1002), any-motion
  (1003), focus (1004), and SGR (1006), each mapped to/from `win.mode` in
  `tsetmode()`/DECRQM (`st.c:1620-1695`, `st.c:1941-1965`).
- Encoding is emitted in `bpress()`: legacy button/release bytes, modifier bits,
  and the SGR `CSI < b ; x ; y M/m` form when `MODE_MOUSESGR` is set
  (`x.c:405-470`).
- Result: PASS (code inspection). No fix required.

### Selection modes

- PRIMARY and CLIPBOARD selections are both handled: `setsel()` owns
  `XA_PRIMARY`, and the `CLIPBOARD` atom is interned and routed through the same
  selection conversion path (`x.c:295-313`, `x.c:709-725`, `x.c:645-691`).

### Keybindings and runtime configuration

- Keybindings are compile-time tables copied from `config.def.h` into the
  git-ignored `config.h` that `x.c` includes (`x.c:80-81`), so changing them
  needs an edit and rebuild. The tables are `shortcuts[]` for keyboard
  shortcuts (`config.def.h:318-357`), `mshortcuts[]` for the alternate-screen
  wheel buttons `Button4`/`Button5`, which send the control bytes `\031`/`\005`
  (`config.def.h:235-238`, `x.c:499-506`), `mkeys[]` for wheel scroll and
  `Mod4`-wheel zoom (`config.def.h:302-308`), and the `key[]` compatibility
  table consumed by `kmap()` (`config.def.h:407`). Input matching also has
  compile-time knobs: `mappedkeys[]` (extra keys to map, `config.def.h:388`),
  `ignoremod` (state bits ignored when matching, `config.def.h:394`), and
  `forceselmod` (modifier that overrides mouse-select, `config.def.h:401`).
  Other tables (`wmprofiles[]`, `aicharnesses[]`, palette/sidebar entry keys)
  configure separate features rather than terminal input.
- Command-line options configure font, geometry, alpha, alternate-screen
  handling, resource class/name, title, startup command/line, window id,
  session restore, and I/O (`-f`, `-g`, `-A`, `-a`, `-c`, `-n`, `-T`/`-t`,
  `-e`/`-l`, `-w`, `-R`, `-i`, `-o`; `-v` prints the version; `x.c:2739-2787`).
  `-n`/`-c` affect the `config_init()` `resources[]` lookups, which honor
  `opt_name`/`opt_class` (`x.c:2678-2681`), whereas `xrdb_load()` hardcodes the
  `st.`/`*.` prefixes (`x.c:2542-2544`), so its font/color/cursor resources
  ignore a custom name/class. `kpress()` tries overlay keys (`pa_key`, `sb_key`,
  `wmkey`) first, then `shortcuts[]`, then `kmap()`, before the input method and
  a raw `ttywrite()` (`x.c:2323-2375`).
- Startup loads Xresources in two passes. `xrdb_load()` (`x.c:2563-2643`,
  called at `x.c:2798`) fills the 256-color palette, foreground, background,
  the `cursorfg` and `reverse-cursor` colors, font, termname, blink timeout,
  bell volume, border width, cursor shape, and `cwscale`/`chscale`.
  `config_init()` (`x.c:2702-2717`, called at `x.c:2804`) then applies the
  `resources[]` table (`config.def.h:196-228`): font, `fontalt0`, `color0`-`15`,
  background, foreground, `cursorColor`, termname, shell, blinktimeout,
  bellvolume, tabspaces, borderpx, `cwscale`/`chscale`, alpha, and
  `ximspot_update_interval`. `cursorshape`, `cursorfg`, and `reverse-cursor` are
  handled only by `xrdb_load()`; `cursorColor` and `cursorfg` are different
  resource names for the cursor color. When both are set, `cursorColor` wins at
  startup because `config_init()` runs second; when `cursorfg` is absent,
  `xrdb_load()` sets `defaultcs = defaultfg` (`x.c:2609`), so `cursorColor`'s
  `colorname[256]` is not read and the cursor uses the foreground.
- `SIGUSR1` runs `reload()` (`x.c:2645-2664`; handler installed at `x.c:2799`
  and `x.c:2807`): it re-runs `xrdb_load()`, reloads colors and fonts,
  recomputes the cell layout via `cresize()`, and redraws. It therefore
  refreshes most `xrdb_load()` values (including `cursorfg` and
  `reverse-cursor`), but not everything: `config_init()` is never re-run, so
  `fontalt0`, `shell`, `tabspaces`, `alpha`, `ximspot_update_interval`, and the
  `cursorColor` name keep their startup values (the re-read `cursorfg`, or the
  foreground fallback, replaces the cursor color; `alpha` is adjustable at
  runtime through the `changealpha` binding); `cursorshape` is not re-applied;
  `termname` only reaches a new child through `setenv("TERM", ...)` at spawn
  (`st.c:673`); and `borderpx` feeds cell math, drawing, and hit-testing
  (`x.c:768-769`, `x.c:1427`, `x.c:1568`, `x.c:489-490`) but neither the window
  is resized nor `xhints()` re-run, so the WM size hints stay stale (`x.c:356`,
  `x.c:934-937`, `x.c:1410`). The startup `xsetcursor(cursorshape)` at
  `x.c:2737` also runs before `xrdb_load()` at `x.c:2798`, so a `st.cursorshape`
  resource is not applied at startup either (DECSCUSR calls `xsetcursor()`
  separately at `st.c:1984`). Compile-time keybindings always need a restart or
  rebuild. Each `reload()` opens a fresh X display in `xrdb_load()` and never
  closes it (`x.c:2573`).
- `xresources` is an example file documenting `st.font`, `st.borderpx`,
  `st.alpha`, `*background`/`*foreground`, and `*color0`-`*color15`
  (`xresources:1-49`). It is not exhaustive: keybindings have no `xresources`
  (or other runtime) equivalent, and many accepted resources (`shell`,
  `termname`, `blinktimeout`, `bellvolume`, `tabspaces`, `cursorColor`,
  `cwscale`/`chscale`, `fontalt0`, cursor shape) are undocumented there.
- Result: PASS (code inspection). No fix required.

## Residual notes

- These audits are static/verify-only, consistent with the spec. Interactive
  mouse and clipboard behaviour still needs a human check on a live X session;
  that is why the manual checklist in `AGENTS.md` remains.
