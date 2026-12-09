#!/usr/bin/env python3
# Test helper: enable xterm mouse reporting on stdin/stdout and log every byte
# the terminal writes back, so a test can tell whether mouse events leaked to
# the program running under an overlay.
import os
import sys
import tty

path = sys.argv[1]
out = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o644)
try:
    tty.setraw(0)
except OSError:
    pass
os.write(1, b"\033[?1003h\033[?1006h")
os.write(out, b"READY\n")
while True:
    data = os.read(0, 4096)
    if not data:
        break
    os.write(out, data)
os.close(out)
