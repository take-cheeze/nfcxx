#!/usr/bin/env python3
"""Check recovery and optionally compare repeated Rust edits in one compiler session."""
import argparse
import os
from pathlib import Path
import statistics
import subprocess
import tempfile
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--trials", type=int, default=0, help="also time this many pairs of edits")
args = parser.parse_args()
root = Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory() as tmp:
    folder = Path(tmp)
    src = folder / "main.rs"
    binary = folder / "program"
    log = folder / "cache log"
    env = dict(os.environ, NFCXX_CACHE=str(folder / "cache dir"), NFCXX_CACHE_LOG=str(log))
    src.write_text('fn main() { println!("one"); }')
    with subprocess.Popen([root / "scripts/mrustc-session.rb", src, "-o", binary],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=env) as session:
        def build(expected="ok"):
            print("build", file=session.stdin, flush=True)
            status = session.stdout.readline().strip()
            if status != expected:
                raise RuntimeError(f"expected {expected}, got {status!r}")

        def output():
            return subprocess.check_output([binary], text=True).strip()

        build()
        assert output() == "one"
        build()
        assert output() == "one"
        assert "mrustc miss " in log.read_text() and "mrustc hit " in log.read_text()
        src.write_text(src.read_text() + "\n// comment only\n")
        build()
        assert output() == "one"
        assert "mrustc-mir hit " in log.read_text()
        build()
        assert log.read_text().splitlines()[-1].startswith("mrustc hit ")
        src.write_text("fn main( {")
        build("failed")
        src.write_text('fn main() { println!("{}", include_str!("data")); }')
        for value in ("two", "three"):
            (folder / "data").write_text(value)
            build()
            assert output() == value
        # Exercise a type error after library binding, then instantiate the
        # same generic collection with different types in successive children.
        for ty, value, expected in [("u32", '"bad"', None), ("u32", "42", "42"),
                                    ("&str", '"hello"', "hello")]:
            src.write_text("fn main() { let mut v = Vec::<" + ty + ">::new(); "
                           + "v.push(" + value + '); println!("{}", v[0]); }')
            build("failed" if expected is None else "ok")
            if expected is not None:
                assert output() == expected
        # The first build of a cache goes through the compiled SSA step, and the worker learns from it: the edits are its.
        builds = log.read_text().split("mrustc miss ")[1:]
        assert "mrustc-backend " not in builds[0] and "mrustc-backend " in builds[-1], builds
        print("session checks passed", flush=True)

        if args.trials:
            source = (root / "tests/mrustc/speed.rs").read_text()
            times = {"ordinary": [], "session": []}
            for i in range(args.trials + 1):
                src.write_text(source.replace("12345", str(12345 + i)))
                checks = []
                for mode in (list(times) if i % 2 else reversed(times)):
                    start = time.monotonic()
                    if mode == "session":
                        build()
                    else:
                        subprocess.run([root / "scripts/mrustc-monomir.sh", src, "-o", binary],
                                       check=True, env=dict(env, NFCXX_CACHE=str(folder / "ordinary")))
                    if i:
                        times[mode].append(round(1000 * (time.monotonic() - start)))
                    rows = output().splitlines()
                    assert len(rows) == 8 and rows[0] == "ready"
                    checks.append([row.split()[:3] for row in rows[1:]])
                assert checks[0] == checks[1]
            for mode, samples in times.items():
                print(mode, samples, "median ms", statistics.median(samples))
        session.stdin.close()
        assert session.wait(timeout=15) == 0

    # With no cache there is nothing to restore in any build: none is the worker's.
    log.write_text("")
    bare = {k: v for k, v in env.items() if k != "NFCXX_CACHE"}
    with subprocess.Popen([root / "scripts/mrustc-session.rb", src, "-o", binary],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=bare) as session:
        for source, expected in [('fn main() { println!("a"); }', "a"), ("fn main( {", None),
                                 ('fn main() { println!("b"); }', "b")]:
            src.write_text(source)
            print("build", file=session.stdin, flush=True)
            assert session.stdout.readline().strip() == ("failed" if expected is None else "ok")
            if expected is not None:
                assert subprocess.check_output([binary], text=True).strip() == expected
        session.stdin.close()
        assert session.wait(timeout=15) == 0
    assert "mrustc-backend " not in log.read_text()
    print("session without a cache passed", flush=True)
