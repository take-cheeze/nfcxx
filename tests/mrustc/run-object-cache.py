#!/usr/bin/env python3
"""Compare two Rust edit sessions and verify relocatable object reuse on Linux x86-64."""
import argparse
from contextlib import ExitStack
import os
from pathlib import Path
import re
import statistics
import subprocess
import tempfile
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--trials", type=int, default=1)
args = parser.parse_args()
if args.trials < 1:
    parser.error("expected at least one trial")
root = Path(__file__).resolve().parents[2]


def program(seed):
    # Independent large functions plus a changing callee and shared string data.
    functions = []
    calls = []
    for i in range(8):
        steps = []
        for j in range(64):
            constant = i * 101 + j + (seed if i == 0 else 1)
            steps.append(f"x = (x ^ (x >> 13)).wrapping_mul({2 * constant + 1});")
        functions.append(f"#[inline(never)] fn f{i}(mut x: u64) -> u64 {{ {' '.join(steps)} x }}")
        calls.append(f"x = f{i}(x);")
    return "\n".join(functions) + f'''
fn main() {{
    let mut x = std::hint::black_box(12345u64);
    {' '.join(calls)}
    println!("revision {seed} {{}}", x);
}}
'''


with tempfile.TemporaryDirectory() as tmp, ExitStack() as stack:
    folder = Path(tmp)
    src = folder / "main.rs"
    src.write_text(program(1))
    sessions = {}
    samples = {}
    for mode in ("ssa", "objects"):
        env = dict(os.environ, NFCXX_CACHE=str(folder / (mode + "-cache")),
                   NFCXX_CACHE_LOG=str(folder / (mode + ".log")),
                   NFCXX_SSA_OBJECT_CACHE=str(int(mode == "objects")))
        sessions[mode] = stack.enter_context(subprocess.Popen(
            [root / "scripts/mrustc-session.rb", src, "-o", folder / mode],
            env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True))
        samples[mode] = []

    for revision in range(1, args.trials + 2):
        src.write_text(program(revision))
        subprocess.run(["rustc", "--edition=2021", src, "-o", folder / "reference"], check=True)
        expected = subprocess.check_output([folder / "reference"])
        for mode in (list(sessions) if revision % 2 else reversed(sessions)):
            p = sessions[mode]
            start = time.monotonic()
            print("build", file=p.stdin, flush=True)
            if p.stdout.readline().strip() != "ok":
                raise RuntimeError(f"{mode} failed on revision {revision}")
            samples[mode].append(round(1000 * (time.monotonic() - start)))
            if subprocess.check_output([folder / mode]) != expected:
                raise RuntimeError(f"{mode} disagrees with rustc on revision {revision}")
        log = (folder / "objects.log").read_text()
        counts = re.findall(r"^mrustc-objects hits=(\d+) misses=(\d+)", log, re.MULTILINE)
        if len(counts) != revision:
            raise RuntimeError(f"missing object cache statistics for revision {revision}")
        hits, misses = map(int, counts[-1])
        if not misses or (revision == 1 and hits) or (revision > 1 and hits < 7):
            raise RuntimeError(f"unexpected cache counts {hits=} {misses=}")
        print(f"revision {revision} {hits=} {misses=}", flush=True)

    for mode, p in sessions.items():
        p.stdin.close()
        if p.wait(timeout=15):
            raise RuntimeError(f"{mode} session failed")
        cold, *edits = samples[mode]
        print(mode, "cold ms", cold, "median edit ms", statistics.median(edits))
