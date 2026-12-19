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
parser.add_argument("--baseline", type=Path, help="also time an earlier mrustc-session.rb with objects enabled")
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
    for kind in ("f32", "f64"):
        steps = [f"x = x * 0.9375 - {j}.125;" for j in range(80)]
        functions.append(f"#[inline(never)] fn scale_{kind}(mut x: {kind}) -> {kind} {{ {' '.join(steps)} x }}")
        calls.append(f"x ^= scale_{kind}(std::hint::black_box(0.625)).to_bits() as u64;")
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
    drivers = {"ssa": root / "scripts/mrustc-session.rb"}
    if args.baseline:
        drivers["original"] = args.baseline.resolve()
    drivers["objects"] = drivers["ssa"]
    for mode, driver in drivers.items():
        env = dict(os.environ, NFCXX_CACHE=str(folder / (mode + "-cache")),
                   NFCXX_CACHE_LOG=str(folder / (mode + ".log")),
                   NFCXX_SSA_OBJECT_CACHE=str(int(mode != "ssa")))
        sessions[mode] = stack.enter_context(subprocess.Popen(
            [driver, src, "-o", folder / mode],
            env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True))
        samples[mode] = []

    for revision in range(1, args.trials + 4):
        # On the data-only edit no newly compiled leaf can supply
        # the checked-shift helper required by the restored integer bodies.
        float_only = revision == args.trials + 3
        data_only = revision == args.trials + 2
        if data_only:
            text = text.replace("revision ", "edited ")
        elif float_only:
            text = text.replace("79.125;", "79.375;", 1)
        else:
            text = program(revision)
        src.write_text(text)
        subprocess.run(["rustc", "--edition=2021", src, "-o", folder / "reference"], check=True)
        expected = subprocess.check_output([folder / "reference"])
        order = list(sessions)
        offset = revision % len(order)
        for mode in order[offset:] + order[:offset]:
            p = sessions[mode]
            start = time.monotonic()
            print("build", file=p.stdin, flush=True)
            if p.stdout.readline().strip() != "ok":
                raise RuntimeError(f"{mode} failed on revision {revision}")
            if not data_only and not float_only:
                samples[mode].append(round(1000 * (time.monotonic() - start)))
            if subprocess.check_output([folder / mode]) != expected:
                raise RuntimeError(f"{mode} disagrees with rustc on revision {revision}")
        log = (folder / "objects.log").read_text()
        counts = re.findall(r"^mrustc-objects hits=(\d+) misses=(\d+) early=(\d+)", log, re.MULTILINE)
        if len(counts) != revision:
            raise RuntimeError(f"missing object cache statistics for revision {revision}")
        hits, misses, early = map(int, counts[-1])
        expected_early = 10 if data_only else (0 if revision == 1 else 9)
        if early != expected_early or (not data_only and not misses) or (revision == 1 and hits):
            raise RuntimeError(f"unexpected cache counts {hits=} {misses=} {early=}")
        print(f"revision {revision} {hits=} {misses=} {early=}", flush=True)

    for mode, p in sessions.items():
        p.stdin.close()
        if p.wait(timeout=15):
            raise RuntimeError(f"{mode} session failed")
        cold, *edits = samples[mode]
        print(mode, "cold ms", cold, "median edit ms", statistics.median(edits))
