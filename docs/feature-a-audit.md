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
- Result: PASS (code inspection). No fix required.

## Residual notes

- These audits are static/verify-only, consistent with the spec. Interactive
  mouse and clipboard behaviour still needs a human check on a live X session;
  that is why the manual checklist in `AGENTS.md` remains.
