"""Time main.rs edits with dependencies prepared by realworld/run_mrustc.sh."""
import os
from pathlib import Path
from statistics import median
import subprocess
import sys
import tempfile
from time import perf_counter


def edit(case, n):
    # Source before/after and the corresponding expected stdout change.
    return {
        "batch": ("format(42u32)", f"format({42+n}u32)", "\n42\n", f"\n{42+n}\n"),
        "clap": ("count * 2", f"count * {2+n}", "world 6", f"world {6+3*n}"),
        "regex": ("released 2024", f"released {2024+10*n}", "2024 03", f"{2024+10*n} 03"),
        "serde-json": ("unwrap() + 1", f"unwrap() + {1+n}", "\n43\n", f"\n{43+n}\n"),
    }[case]


def compare(src, flags, work):
    source = (src / "src/main.rs").read_text()
    expected = (src / "expected.txt").read_text().rstrip("\n")
    drivers = [("current", Path.cwd() / "scripts/mrustc-monomir.sh")]
    if os.getenv("MRUSTC_BASELINE"):
        drivers.insert(0, ("baseline", Path(os.environ["MRUSTC_BASELINE"]).resolve()))
    times = {label: [] for label, _ in drivers}
    trials = int(os.getenv("MRUSTC_EDIT_TRIALS", "3"))
    if trials < 1:
        raise ValueError("MRUSTC_EDIT_TRIALS must be positive")
    main = work / "main.rs"
    for n in range(trials + 1):
        old, new, before, after = edit(src.name, n)
        if source.count(old) != 1 or expected.count(before) != 1:
            raise ValueError(f"stale edit fixture for {src.name}")
        main.write_text(source.replace(old, new))
        for label, driver in (reversed(drivers) if n % 2 else drivers):
            binary = work / label
            log = work / (label + ".log")
            log.write_text("")
            env = dict(os.environ, NFCXX_CACHE=str(work / (label + "-cache")),
                       NFCXX_CACHE_LOG=str(log))
            start = perf_counter()
            subprocess.run([driver, main, "-o", binary, *flags], env=env, check=True)
            elapsed = (perf_counter() - start) * 1000
            if subprocess.check_output([binary], text=True).rstrip("\n") != expected.replace(before, after):
                raise RuntimeError(f"{src.name} {label} edit {n} output mismatch")
            if n:
                times[label].append(elapsed)
            print(f"{src.name} {label} edit={n} {elapsed:.0f} ms", flush=True)
    for label, samples in times.items():
        print(f"{src.name} {label} median {median(samples):.0f} ms")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        compare(Path(sys.argv[1]), sys.argv[2:], Path(tmp))
