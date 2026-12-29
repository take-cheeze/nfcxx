#!/usr/bin/env python3
"""Seeded bugs in the proved Lean code (lean/Spec/README.md, "Seeded bugs").

Each mutant in mutants.py is one wrong edit of a definition under lean/. For each, in turn: the edit is made, the
libraries and tools are rebuilt, and the outcome is one of

  proof     lake no longer builds: a proof does not go through for the wrong definition
  statement lake builds, and a locked statement or the axioms under a proof differ (never expected: the edits are
            to definitions)
  cases     lake builds, and the tool built by lake answers a case file of the suites differently
  survives  none of them: the wrong code builds and every answer the suites look at is the same

and is compared with the outcome mutants.py expects. A mutant in proved code must end in `proof`; one in the text
layers, which the theorems do not cover, must end in `cases`. The file is put back after each mutant, and at exit.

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

TARGETS = ["NfcxxIR", "Autograd", "Arith", "Vision", "nfcxx_ir", "onnx_autograd", "proved_arith", "vision_onnx"]


def sh(cmd, cwd=root, env=None):
    return subprocess.run(cmd, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


def build():
    return sh(["lake", "build"] + TARGETS, cwd=lean)


def answers():
    """What the suites compare, from the tools lake built: one string per suite."""
    out = {}
    bin_ = os.path.join(lean, ".lake", "build", "bin")
    cases = os.path.join(root, "tests", "lean-pathb", "autograd", "cases")
    acc = []
    for f in sorted(os.listdir(cases)):
        if f.endswith(".txt"):
            r = sh([os.path.join(bin_, "onnx_autograd"), f], cwd=cases)
            acc.append(f"{f}\n{r.stdout}exit {r.returncode}\n")
    out["autograd"] = "".join(acc)
    acc = []
    with open(os.path.join(root, "tests", "lean-pathb", "arith", "cases.txt")) as fh:
        for line in fh.read().split("\n"):
            if line:
                acc.append(sh([os.path.join(bin_, "proved_arith"), line]).stdout)
    out["arith"] = "".join(acc)
    acc = []
    with open(os.path.join(root, "tests", "lean-pathb", "vision", "cases.txt")) as fh:
        for line in fh.read().split("\n"):
            if line:
                acc.append(sh([os.path.join(bin_, "vision_onnx")] + line.split("/")).stdout)
    out["vision"] = "".join(acc)
    r = sh(["bash", os.path.join(root, "tests", "lean", "run.sh")])
    out["ir"] = "\n".join(l for l in r.stdout.split("\n") if l.startswith(("ok", "FAIL"))) + f"\nexit {r.returncode}"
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
                    differ = [k for k in base if base[k] != now[k]]
                    outcome = "cases" if differ else "survives"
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
