#!/usr/bin/env python3
"""Seeded bugs in the proved Lean code (lean/Spec/README.md, "Seeded bugs").

Each mutant in mutants.py is one wrong edit of a definition under lean/. For each, in turn: the edit is made, the
libraries and tools are rebuilt, and the outcome is one of

  proof     lake no longer builds: a proof does not go through for the wrong definition
  statement lake builds, and a locked statement or the axioms under a proof differ (never expected: the edits are
            to definitions)
  read      lake builds, and a node of the caller, run as ONNX defines it, no longer gives what the program the
            readers made of it has (lean/AutogradCheck.lean, tests/lean-pathb/autograd/nodes.sh)
  nodes     lake builds, and the ONNX nodes the emitter writes no longer compute the proved gradient (the same)
  cases     lake builds, and the tool built by lake answers a case of the suites differently from what the suite
            has written down (the .want files of tests/lean-pathb, the outcomes of tests/lean/run.sh)
  survives  none of them: the wrong code builds and every answer the suites look at is the same

and is compared with the outcome mutants.py expects. A mutant in proved code must end in `proof`; one in the readers of
ONNX nodes in `read` and one in the emitter in `nodes`, which no theorem covers; one in the other text layers, which
nothing but the written answers holds in place, in `cases`. The file is put back after each mutant, and at exit.

  tests/lean/mutants/run.py            # every mutant, about a minute each
  tests/lean/mutants/run.py NAME...    # those
Exit 77 (skip) without lean and lake.
"""
import os, shutil, subprocess, sys, tempfile

here = os.path.dirname(os.path.abspath(__file__))
root = os.path.normpath(os.path.join(here, "..", "..", ".."))
lean = os.path.join(root, "lean")
sys.dont_write_bytecode = True
sys.path.insert(0, here)
from mutants import MUTANTS  # noqa: E402

TARGETS = ["NfcxxIR", "Autograd", "Arith", "Vision", "PathBProved", "nfcxx_ir", "onnx_autograd",
           "onnx_autograd_check", "proved_arith", "vision_onnx"]


def sh(cmd, cwd=root, env=None):
    return subprocess.run(cmd, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


def build():
    return sh(["lake", "build"] + TARGETS, cwd=lean)


def answers():
    """What the suites compare, from the tools lake built: for each suite, whether it is what the suite wants."""
    out = {}
    bin_ = os.path.join(lean, ".lake", "build", "bin")
    suites = os.path.join(root, "tests", "lean-pathb")
    cases = os.path.join(suites, "autograd", "cases")
    good = True
    for f in sorted(os.listdir(cases)):
        if f.endswith(".txt"):
            r = sh([os.path.join(bin_, "onnx_autograd"), f], cwd=cases)
            with open(os.path.join(cases, f[:-4] + ".want")) as fh:
                good = good and (r.stdout + f"exit {r.returncode}\n").rstrip("\n") == fh.read().rstrip("\n")
    out["autograd"] = good
    # Only a difference the checker finds: a case the mutant makes it skip (the reader now refuses the program) is
    # noticed by nodes.sh from the .want file, which is the written answers at work, not the check.
    names = sorted(f for f in os.listdir(cases) if f.endswith(".txt"))
    fails = [l for l in sh([os.path.join(bin_, "onnx_autograd_check")] + names, cwd=cases).stdout.split("\n")
             if l.startswith("FAIL")]
    out["read"] = not any(": the program's " in l for l in fails)
    out["nodes"] = not any(": the program's " not in l for l in fails)
    acc = []
    with open(os.path.join(suites, "arith", "cases.txt")) as fh:
        for line in fh.read().split("\n")[:-1]:
            acc.append(sh([os.path.join(bin_, "proved_arith"), line]).stdout.replace("\n", "/") + "\n")
    with open(os.path.join(suites, "arith", "cases.want")) as fh:
        out["arith"] = "".join(acc) == fh.read()
    acc = []
    with open(os.path.join(suites, "vision", "cases.txt")) as fh:
        for line in fh.read().split("\n")[:-1]:
            acc.append(sh([os.path.join(bin_, "vision_onnx")] + line.split("/")).stdout)
    with open(os.path.join(suites, "vision", "cases.want")) as fh:
        out["vision"] = "".join(acc) == fh.read()
    out["ir"] = sh(["bash", os.path.join(root, "tests", "lean", "run.sh")]).returncode == 0
    return out


def statements(work):
    env = dict(os.environ, NFCXX_SPEC_LIST=os.path.join(lean, "Spec", "theorems.txt"),
               NFCXX_SPEC_OUT=os.path.join(work, "now"))
    r = sh(["lake", "env", "lean", os.path.join(root, "tests", "lean", "statements", "Dump.lean")], cwd=lean, env=env)
    if r.returncode != 0:
        return False
    with open(os.path.join(work, "now")) as a, open(os.path.join(lean, "Spec", "statements.txt")) as b:
        return a.read() == b.read()


def main():
    if not shutil.which("lake") or not shutil.which("lean"):
        print("SKIP tests/lean/mutants: need lean and lake")
        return 77
    chosen = [m for m in MUTANTS if not sys.argv[1:] or m["name"] in sys.argv[1:]]
    work = tempfile.mkdtemp(prefix="lean-mutants-")
    r = build()
    if r.returncode != 0:
        print(r.stdout[-2000:]); print("FAIL tests/lean/mutants: the unchanged tree does not build")
        return 1
    base = answers()
    if not all(base.values()):
        print("FAIL tests/lean/mutants: the unchanged tree fails " + ", ".join(k for k in base if not base[k]))
        return 1
    fail = 0
    tally = {}
    try:
        for m in chosen:
            path = os.path.join(lean, m["file"])
            with open(path) as fh:
                original = fh.read()
            if original.count(m["old"]) != 1:
                print(f"FAIL {m['name']}: the text to change is in {m['file']} {original.count(m['old'])} times, not once")
                fail = 1
                continue
            try:
                with open(path, "w") as fh:
                    fh.write(original.replace(m["old"], m["new"]))
                if build().returncode != 0:
                    outcome = "proof"
                elif not statements(work):
                    outcome = "statement"
                else:
                    now = answers()
                    differ = [k for k in now if not now[k]]
                    outcome = next((k for k in ("read", "nodes") if k in differ), "cases" if differ else "survives")
            finally:
                with open(path, "w") as fh:
                    fh.write(original)
            tally[outcome] = tally.get(outcome, 0) + 1
            ok = outcome == m["expect"]
            if not ok:
                fail = 1
            print(f"{'ok  ' if ok else 'FAIL'} {m['name']}: {outcome}" + ("" if ok else f" (expected {m['expect']})") +
                  f"  [{m['file']}: {m['what']}]", flush=True)
    finally:
        shutil.rmtree(work, ignore_errors=True)
        build()
    print(("PASS" if not fail else "FAIL") + " tests/lean/mutants: " +
          ", ".join(f"{v} {k}" for k, v in sorted(tally.items())))
    return fail


if __name__ == "__main__":
    sys.exit(main())
