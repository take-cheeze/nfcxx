#!/usr/bin/env python3
"""Exercise crate flags and dependency replacement in a persistent Rust frontend."""
import os
from pathlib import Path
import subprocess
import tempfile
import time

root = Path(__file__).resolve().parents[2]
compiler = Path(os.getenv("MRUSTC", root / "build/mrustc/src/bin/mrustc")).absolute()
std = Path(os.getenv("MRUSTC_STD", root / "build/mrustc/src/output-1.90.0")).absolute()


class Work(tempfile.TemporaryDirectory):
    """A directory that a process a session left (one that makes a link's base) can still be writing in at the end."""

    def cleanup(self):
        for _ in range(100):
            try:
                return super().cleanup()
            except OSError:
                time.sleep(0.1)
        super().cleanup()


with Work() as tmp:
    work = Path(tmp)
    libs = work / "libs"
    libs.mkdir()
    for f in std.glob("*.rlib*"):
        (libs / f.name).symlink_to(f)
    env = dict(os.environ, MRUSTC_STD=str(libs), MRUSTC=str(compiler),
               MRUSTC_TARGET_VER="1.90", NFCXX_CACHE=str(work / "cache"))

    def dependency(n):
        (work / "demo.rs").write_text(f"pub fn value() -> u32 {{ {n} }}")
        subprocess.run([compiler, "demo.rs", "-L", libs, "--edition", "2021",
                        "--crate-name", "demo", "--crate-type", "rlib",
                        "-o", libs / "libdemo.rlib"], env=env, check=True,
                       stdout=subprocess.DEVNULL, cwd=work)

    command = [root / "scripts/mrustc-session.rb", "main.rs", "-o", "app",
               "--crate-name", "example", "--crate-tag", "0_1_0", "--crate-type", "bin",
               "--extern", "demo=libs/libdemo.rlib", "--cfg", "session_test", "-O"]

    def build(session, offset, expected):
        (work / "main.rs").write_text(
            '#[cfg(session_test)] fn main() { println!("{}", demo::value() + '
            + str(offset) + '); }')
        print("build", file=session.stdin, flush=True)
        assert session.stdout.readline().strip() == "ok"
        assert subprocess.check_output([work / "app"], text=True).strip() == str(expected)

    dependency(17)
    with subprocess.Popen(command, cwd=work, env=env, stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, text=True) as session:
        build(session, 1, 18)
        build(session, 2, 19)
        dependency(42)
        build(session, 2, 44)
        session.stdin.close()
        assert session.wait(timeout=15) == 0
    print("session crate checks passed")
