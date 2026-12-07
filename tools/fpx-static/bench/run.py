"""Dynamic evaluation (Section VI, Tables IV-VI): run each benchmark under the detector
with all checks (GPU-FPX's default), with ILA's checks and with DFG's checks; report the
checks inserted, the FP32 exceptions found and the wall-clock time (mean of --reps runs).

    python3 tools/fpx-static/bench/run.py [--reps 3] [--only LU,FDTD-2D] [--mufu-ftz]

Needs build/fpx/out (bench/build.sh), build/fpx/detector/fpx_detector.so
(detector/build.sh) and, for the programs that read input files, $RODINIA_DATA
(rodinia_3.1/data) and $PARBOIL_DATA (bench/gen_parboil.py's output). Programs whose inputs are
missing are skipped with a note.
"""

import argparse
import os
import statistics
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
sys.path.insert(0, os.path.join(HERE, ".."))

from fpxstatic import analysis  # noqa: E402
from fpxstatic.__main__ import load  # noqa: E402

OUT = os.environ.get("FPX_OUT", os.path.join(ROOT, "build", "fpx", "out"))
DETECTOR = os.environ.get("FPX_DETECTOR", os.path.join(ROOT, "build", "fpx", "detector", "fpx_detector.so"))
RD = os.environ.get("RODINIA_DATA", os.path.join(ROOT, "build", "fpx", "bench", "rodinia_3.1", "data"))
PD = os.environ.get("PARBOIL_DATA", os.path.join(ROOT, "build", "fpx", "bench", "parboil-datasets"))
SRC = os.path.join(ROOT, "build", "fpx", "bench")

# name -> (argv after the program, files that must exist, working directory)
PROGRAMS = {
    "LPS": ([], [], None),
    # Parboil inputs from bench/gen_parboil.py (synthetic, in Parboil's formats)
    "cutcp": (["-i", f"{PD}/cutcp/watbox.pqr"], [f"{PD}/cutcp/watbox.pqr"], None),
    "sgemm": (["-i", f"{PD}/sgemm/matrix1.txt,{PD}/sgemm/matrix2t.txt,{PD}/sgemm/matrix2t.txt"],
              [f"{PD}/sgemm/matrix1.txt"], None),
    "histo": (["-i", f"{PD}/histo/img.bin", "--", "20", "4"], [f"{PD}/histo/img.bin"], None),
    "LU": ([], [], None),
    "2DConv": ([], [], None),
    "3DConv": ([], [], None),
    "ATAX": ([], [], None),
    "BICG": ([], [], None),
    "FDTD-2D": ([], [], None),
    "GEMVER": ([], [], None),
    "GRAMSCHM": ([], [], None),
    "mvt": ([], [], None),
    "SYR2K": ([], [], None),
    "hotspot3D": (["512", "8", "100", f"{RD}/hotspot3D/power_512x8", f"{RD}/hotspot3D/temp_512x8", "/dev/null"],
                  [f"{RD}/hotspot3D/power_512x8"], None),
    "backprop": (["65536"], [], None),
    "hotspot": (["512", "2", "2", f"{RD}/hotspot/temp_512", f"{RD}/hotspot/power_512", "/dev/null"],
                [f"{RD}/hotspot/temp_512"], None),
    "heartwall": ([f"{RD}/heartwall/test.avi", "20"], [f"{RD}/heartwall/test.avi"], None),
    # myocyte reads y.txt and params.txt from its working directory
    "myocyte": (["100", "1", "0"], [f"{RD}/myocyte/y.txt"], f"{RD}/myocyte"),
}


def run(prog, args, cwd, env_extra):
    env = dict(os.environ, **env_extra)
    cuda = os.environ.get("CUDA_HOME", "/usr/local/cuda")
    env["PATH"] = os.path.join(cuda, "bin") + os.pathsep + env.get("PATH", "")  # NVBit runs cuobjdump
    t0 = time.perf_counter()
    p = subprocess.run([os.path.join(OUT, prog)] + args, cwd=cwd or OUT, env=env,
                       capture_output=True, text=True)
    return time.perf_counter() - t0, p


def parse_report(path):
    exc, checks = {}, {}
    with open(path) as fh:
        for line in fh:
            if line.startswith("# checks"):
                for kv in line.split("\t")[1:]:
                    k, v = kv.strip().split("=")
                    checks[k] = int(v)
            elif not line.startswith("#"):
                kind, prec = line.split("\t")[:2]
                if prec == "FP32":
                    exc[kind] = exc.get(kind, 0) + 1
    return exc, checks


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--only")
    ap.add_argument("--mufu-ftz", action="store_true")
    ap.add_argument("--no-sub", action="store_true",
                    help="ILA/DFG without the subnormal check on unflagged instructions (FPX_SUB=0)")
    a = ap.parse_args(argv)
    if not os.path.exists(DETECTOR):
        sys.exit(f"no detector at {DETECTOR}: run tools/fpx-static/detector/build.sh")
    names = a.only.split(",") if a.only else list(PROGRAMS)
    work = os.path.join(ROOT, "build", "fpx", "run")
    os.makedirs(work, exist_ok=True)
    rows = []
    for name in names:
        args, need, cwd = PROGRAMS[name]
        missing = [f for f in need if not os.path.exists(f)]
        if missing or not os.path.exists(os.path.join(OUT, name)):
            print(f"skip {name}: missing {missing or os.path.join(OUT, name)}", file=sys.stderr)
            continue
        funcs = load(os.path.join(OUT, name))
        row = {"name": name}
        base_t = [run(name, args, cwd, {})[0] for _ in range(a.reps)]
        row["plain"] = statistics.mean(base_t)
        for mode in ("fpx", "ila", "dfg"):
            env = {"LD_PRELOAD": DETECTOR}
            if mode != "fpx":
                dec = getattr(analysis, mode)(funcs, mufu_ftz=a.mufu_ftz)
                flags = os.path.join(work, f"{name}.{mode}.tsv")
                with open(flags, "w") as fh:
                    analysis.write_flags(dec, fh, mode)
                env["FPX_FLAGS"] = flags
                if a.no_sub:
                    env["FPX_SUB"] = "0"
            times = []
            for i in range(a.reps):
                rep = os.path.join(work, f"{name}.{mode}{'.nosub' if a.no_sub else ''}.report")
                env["FPX_REPORT"] = rep
                t, p = run(name, args, cwd, env)
                if p.returncode != 0:
                    print(f"{name} {mode}: exit {p.returncode}\n{p.stderr[-2000:]}", file=sys.stderr)
                times.append(t)
            row[mode] = statistics.mean(times)
            row[mode + "_exc"], row[mode + "_checks"] = parse_report(rep)
        rows.append(row)
        print_row(row)
    return rows


def print_row(r):
    def c(m, k):
        return str(r[m + "_checks"].get(k, 0))

    def e(m, k):
        return str(r[m + "_exc"].get(k, 0))

    print(f"{r['name']:10s} checks NaN {'/'.join(c(m, 'NaN') for m in ('fpx', 'ila', 'dfg')):>16s}"
          f" INF {'/'.join(c(m, 'INF') for m in ('fpx', 'ila', 'dfg')):>16s}"
          f" DIV0 {'/'.join(c(m, 'DIV0') for m in ('fpx', 'ila', 'dfg')):>10s}"
          f" | found NaN {'/'.join(e(m, 'NaN') for m in ('fpx', 'ila', 'dfg'))}"
          f" INF {'/'.join(e(m, 'INF') for m in ('fpx', 'ila', 'dfg'))}"
          f" SUB {'/'.join(e(m, 'SUB') for m in ('fpx', 'ila', 'dfg'))}"
          f" DIV0 {'/'.join(e(m, 'DIV0') for m in ('fpx', 'ila', 'dfg'))}"
          f" | s plain {r['plain']:.3f} fpx {r['fpx']:.3f} ila {r['ila']:.3f} dfg {r['dfg']:.3f}",
          flush=True)


if __name__ == "__main__":
    main()
