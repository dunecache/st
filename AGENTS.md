# AGENTS.md

## Project

This is **st** — suckless terminal, a minimal virtual terminal emulator for X11. This fork is customized with vi-like normal mode (visual selection, yank, search, history overlay) and snazzy theming.

Version: 0.8.5

## Repository layout

```
st.c            # Main entry: terminal emulation, VT parsing, pty/spawning, screen/history/selection
st.h            # Core header: types (Glyph, Line), mode enums, attribute flags, shared macros
x.c             # X11 windowing/drawing: window creation, X events, Xft fonts, colors, clipboard, shortcuts
win.h           # Window state flags and drawing function declarations
hb.c            # Harfbuzz text shaping (ligatures, complex scripts)
boxdraw.c       # Direct rendering of Unicode box-drawing / braille characters
boxdraw_data.h  # 16-bit bitmask lookup table for box-drawing/braille shapes
normalMode.c    # Vi-like normal mode: motions, operators (yank), visual selection, search
normalMode.h    # Normal-mode state machine and key-handler declarations
utils.h         # Dynamic-array helper (UTF-8 buffers) used by normal mode
arg.h           # Minimal suckless command-line argument parsing macros
config.def.h    # Default runtime config: font, shell, colors, keybindings, latency (copy to config.h)
config.mk       # Build settings: paths, X11/lib flags, compiler
Makefile        # Builds st and runs tests; installs binaries + man page
tests/          # Automated harnesses: vt-smoke, wm-smoke, sidebar-smoke, perf, asan-smoke
default.nix     # Nix package derivation
flake.nix / flake.lock  # Nix flake for reproducible builds
st.desktop      # Freedesktop application menu entry
st.png          # Application icon
st.1            # Man page
st.info         # Info documentation / terminfo source
xresources      # Example X resources (colors, font, transparency)
st-copyout      # Helper script: copy selection
st-urlhandler   # Helper script: URL handling
LICENSE         # MIT/X Consortium license
.gitignore      # Ignores config.h, st, *.o, *.rej, *.orig
```

Build artifacts (`config.h`, `st`, `*.o`, `*.rej`, `*.orig`) are git-ignored — never commit them.

## Build

```sh
# Copy default config if you want to customize (optional)
cp config.def.h config.h
# Edit config.h to taste (font, shell, colors, keybindings)

# Build
make

# Install (adjust PREFIX/DESTDIR in config.mk as needed)
sudo make install

# Uninstall
sudo make uninstall

# Clean
make clean
```

The Makefile compiles the sources listed in `SRC`. It links against X11, Xft, fontconfig, freetype2, harfbuzz, glib-2.0, sqlite, gd, and libutil. See `config.mk` for exact flags.

Scrollback capacity is `HISTSIZE` (default 2000, defined in `st.h`). Override it at build time, for example `make CPPFLAGS=-DHISTSIZE=5000`; `config.mk` has a commented example.

SQLite is only used for optional session persistence: it is enabled by default (`USE_SQLITE=1` in `config.mk`) and can be dropped with `make USE_SQLITE=0`.

Build output binary is `st` (installed to `$(PREFIX)/bin`, default `/usr/local/bin`). Helpers `st-copyout` and `st-urlhandler` are installed alongside.

## Runtime

```sh
st                      # launch with default shell
st -e vim               # run a command instead of the shell
st -f "Font:pixelsize=14"   # override font
st -g 80x24             # override geometry
st -t "title"           # set window title
```

Key defaults: `Ctrl-Shift-C`/`V` copy/paste, `Ctrl-Shift-+`/`-` zoom, `Alt-Enter` fullscreen, `Alt-` up/down scrollback. Normal-mode bindings live in `config.def.h` (vim-style `h/j/k/l`, `v`/`V` visual, `y` yank, `/` search).

See `st.1` and `xresources` for the full option list and example color scheme.

## Testing / verification

Automated harnesses live in `tests/` and run under `bash` (they use `read -t`/`-d`, `seq`, `date +%s%N`, so they are not POSIX `sh`). `Xvfb` must be available.

```sh
make test    # vt-smoke + wm-smoke + sidebar-smoke under Xvfb
make perf    # startup latency, idle CPU, and VmRSS budgets (env-overridable)
```

`tests/perf.sh` accepts `N`, `IDLE_SECONDS`, `MAX_STARTUP_MS`, `MAX_IDLE_CPU`, and `MAX_RSS_MB`. Both targets print per-check PASS/FAIL and exit nonzero on failure. `tests/asan-smoke.sh` builds/runs an AddressSanitizer variant.

Manual checks that complement the harnesses:

1. Build succeeds with `make` and produces no warnings beyond the usual.
2. Launch `st` and confirm a shell appears, fonts render, and copy/paste works.
3. Test normal mode: enter with the configured key, try visual selection (`v`) and yank (`y`).
4. Test box drawing: run a command that outputs box-drawing characters (e.g. `tree` or `tmux`) and confirm crisp borders.
5. `make install` then `st --version` (or check the man page) confirms installation.
6. After editing `config.def.h`/`config.h`, rebuild with `make clean && make` to pick up changes.

## Coding guidelines

- Keep changes small and consistent with the suckless style: C89/C99, minimal dependencies, no heap bloat.
- Edit `config.def.h` for defaults; users copy to `config.h` for local overrides (never commit `config.h`).
- When adding source files, add them to `SRC` in the `Makefile` and update the object/dependency rules.
- UI/drawing changes touch `x.c`, `win.h`, `boxdraw.c`; terminal logic touches `st.c`/`st.h`; shaping touches `hb.c`; normal-mode features touch `normalMode.c`/`normalMode.h`/`utils.h`.
- Prefer static/inline helpers and macros over large structs. Avoid third-party libraries beyond the existing X11/FreeType/Harfbuzz/Glib/Gd stack.

## Conventions

- Commit messages: short, imperative, lowercase where appropriate (suckless tradition).
- Do not commit build artifacts (`config.h`, `st`, `*.o`).
- `config.mk` pins `VERSION = 0.8.5`; bump it in both `config.mk` and `default.nix` when releasing.
- Nix users: use `default.nix` / `flake.nix` for reproducible builds; `preInstall` sets up terminfo via `tic -sx st.info`.
