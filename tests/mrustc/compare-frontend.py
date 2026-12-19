#!/usr/bin/env python3
"""Time fresh mrustc processes against one library build and check exact MIR."""
import argparse
import os
from pathlib import Path
import statistics
import subprocess
import tempfile
import time

root = Path(__file__).resolve().parents[2]
default = root / "build/mrustc/src"
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--baseline", required=True, type=Path, help="previous mrustc executable")
parser.add_argument("--trials", type=int, default=7)
parser.add_argument("source", nargs="?", type=Path, default=root / "tests/mrustc/speed.rs")
args = parser.parse_args()
if args.trials < 1:
    parser.error("--trials must be positive")
compilers = [args.baseline.resolve(), os.getenv("MRUSTC", default / "bin/mrustc")]
std = os.getenv("MRUSTC_STD", default / "output-1.90.0")
env = dict(os.environ)
env.setdefault("MRUSTC_TARGET_VER", "1.90")
times = [[], []]
with tempfile.TemporaryDirectory() as tmp:
    output = Path(tmp) / "prog"
    mir = output.with_suffix(".mir")
    for trial in range(args.trials + 1):
        dumps = []
        for index in (trial % 2, 1 - trial % 2):
            mir.unlink(missing_ok=True)
            cmd = [compilers[index], args.source, "-o", output, "-L", std, "--edition", "2021",
                   "-C", "codegen-type=monomir", "-O"]
            start = time.perf_counter()
            subprocess.run(cmd, env=env, check=True, stdout=subprocess.DEVNULL)
            elapsed = time.perf_counter() - start
            if trial:
                times[index].append(round(elapsed * 1000, 1))
            dumps.append(mir.read_bytes())
        if not dumps[0] or dumps[0] != dumps[1]:
            raise SystemExit(f"MIR mismatch on trial {trial}")
for label, samples in zip(("baseline", "current"), times):
    print(label, samples, "median ms", statistics.median(samples))
