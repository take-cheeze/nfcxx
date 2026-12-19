#!/usr/bin/env python3
"""Measure time to first output and in-process kernel times for a shared Rust source."""
import argparse
import os
from pathlib import Path
import statistics
import subprocess
import tempfile
import time

here = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--relax", required=True, type=Path, help="release build of the Relax runner")
parser.add_argument("--baseline", type=Path, help="optional older mrustc-monomir.sh")
parser.add_argument("--session", action="store_true", help="also measure a persistent Linux mrustc session")
parser.add_argument("--optimized", action="store_true", help="pass -O to all mrustc drivers")
parser.add_argument("--trials", type=int, default=3)
parser.add_argument("--linker", help="also measure nfcxx with NFCXX_LD set to this linker")
args = parser.parse_args()
if args.trials < 1:
    parser.error("--trials must be positive")
source = (here / "speed.rs").read_text()
drivers = {"nfcxx": here.parents[1] / "scripts/mrustc-monomir.sh"}
if args.baseline:
    drivers["before"] = args.baseline.resolve()
if args.linker:
    drivers["nfcxx-" + args.linker] = drivers["nfcxx"]
tools = ["rustc", "relax", *drivers]
if args.session:
    tools.append("session")
samples = {name: [] for name in tools}
checksums = {}


def measure(name, folder, phase, session):
    src = folder / "src/main.rs"
    binary = folder / "prog"
    env = dict(os.environ, NFCXX_CACHE=str(folder / "objects"))
    env.pop("NFCXX_CACHE_LOG", None)
    env.pop("NFCXX_LD", None)
    if name.startswith("nfcxx-"):
        env["NFCXX_LD"] = args.linker
    start = time.perf_counter()
    if name == "session":
        # Launch inside the first timed measurement, including library loading.
        if not session:
            cmd = [here.parents[1] / "scripts/mrustc-session.rb", src, "-o", binary]
            if args.optimized:
                cmd.append("-O")
            session.append(subprocess.Popen(cmd, cwd=folder, env=env, stdin=subprocess.PIPE,
                                            stdout=subprocess.PIPE, text=True))
        proc = session[0]
        print("build", file=proc.stdin, flush=True)
        if proc.stdout.readline().strip() != "ok":
            raise RuntimeError(f"session build failed in {phase}")
        compiled = time.perf_counter() - start
        command = [binary]
    elif name == "relax":
        command = [args.relax.resolve(), "run", "--quiet", "rustbench"]
        compiled = 0
    else:
        compiler = [drivers[name]] if name in drivers else ["rustc", "--edition", "2021", "-O"]
        if name in drivers and args.optimized:
            compiler.append("-O")
        subprocess.run([*compiler, src, "-o", binary], cwd=folder, env=env, check=True)
        compiled = time.perf_counter() - start
        command = [binary]
    with subprocess.Popen(command, cwd=folder, env=env, stdout=subprocess.PIPE, text=True) as p:
        marker = p.stdout.readline().strip()
        ready = time.perf_counter() - start
        rows = [list(map(int, line.split())) for line in p.stdout]
        if p.wait() or marker != "ready" or len(rows) != 7:
            raise RuntimeError(f"{name}: invalid benchmark output")
    for row in rows:
        if len(row) != 6 or row[:3] != checksums.setdefault(phase, row[:3]):
            raise RuntimeError(f"{name}: checksum mismatch in {phase}: {row}")
    # Allow Relax time to optimize hot functions. Report the last three passes.
    kernels = [statistics.median(row[i] for row in rows[-3:]) / 1e6 for i in range(3, 6)]
    return [compiled * 1000, ready * 1000, *kernels]


for trial in range(args.trials):
    with tempfile.TemporaryDirectory() as tmp:
        for name in tools[trial % len(tools):] + tools[:trial % len(tools)]:
            folder = Path(tmp) / name
            (folder / "src").mkdir(parents=True)
            (folder / "Cargo.toml").write_text('[package]\nname="rustbench"\nversion="0.1.0"\nedition="2021"\n')
            src = folder / "src/main.rs"
            src.write_text(source)
            session = []
            try:
                cold = measure(name, folder, "original", session)
                warm = measure(name, folder, "original", session)
                src.write_text(source.replace("12345", "12346"))
                edit = measure(name, folder, "edited", session)
            finally:
                if session:
                    session[0].stdin.close()
                    if session[0].wait() != 0:
                        raise RuntimeError("session failed to shut down")
            samples[name].append([cold[0], cold[1], warm[1], edit[1], *warm[2:]])
            print(trial + 1, name, *(round(t, 3) for t in samples[name][-1]), flush=True)

print("median ms: tool compile ready repeat edit mix scan float")
for name, values in samples.items():
    print(name, *(round(statistics.median(col), 3) if i or name != "relax" else "-"
                  for i, col in enumerate(zip(*values))))
