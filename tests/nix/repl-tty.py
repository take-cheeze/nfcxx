# "nix repl" on a terminal: python3 repl-tty.py NFCNIX. Types keys and prints what the evaluations print.
import os
import pty
import select
import signal
import sys

pid, fd = pty.fork()
if pid == 0:
    os.execvpe(sys.argv[1], [sys.argv[1], "repl"], dict(os.environ, TERM="xterm", NO_COLOR="1"))


def until(what):   # reads up to WHAT, at most for 20 s
    got = ""
    while what not in got:
        if not select.select([fd], [], [], 20)[0]:
            os.kill(pid, signal.SIGTERM)
            sys.exit(f"no {what!r} in {got!r}")
        try:
            got += os.read(fd, 65536).decode(errors="replace")
        except OSError:
            sys.exit(f"ended before {what!r}: {got!r}")
    return got


ready = "\rnix-repl> \x1b[K\r\x1b[10C"
until(ready)
busy = "builtins.foldl' (a: b: a + builtins.foldl' (c: d: (e: c + e) d) 0 (builtins.genList (x: x) 1000)) 0 (builtins.genList (x: x) 1000000)"
for keys, end in [
    ("1 + 1\r", ready),
    ("builtins.concatStr\t \"-\" [ \"a\" \"b\" ]\r", ready),   # completion
    ("\x1b[A\x1b[A\r", ready),                                  # the line before the last
    ("\"é日本\"\x1b[D\x1b[D\x7fx\r", ready),                      # editing
    ("(1 +\r", "        > \x1b[K\r\x1b[10C"),
    ("6)\r", ready),
    ("\x12Strings\r", ready),                                   # a search
    ("[ 1\x03", ready),
    (busy + "\r", "\r\n"),
    ("\x03", ready),
]:
    os.write(fd, keys.encode())
    lines = until(end).split("\r\n")[1:-1]
    print("\n".join(x for x in lines if x and "show-trace" not in x), flush=True)
os.write(fd, b"\x04")
print(os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]))
