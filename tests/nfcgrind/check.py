"""Reads callgrind-format files (nfcgrind's and callgrind's) for tests/nfcgrind/run.sh.

  check.py summary OUT                       totals, the self Ir of the program's functions, checks of the file's form
  check.py compare [--skip-line=N]... SRC A B FN...  the self Ir of each FN and of each line of SRC (but N) must agree
  check.py calls OUT CALLER CALLEE N         CALLER calls CALLEE N times in all
  check.py fn OUT FN                         prints the self Ir of FN (callgrind's FN'2 and deeper levels summed into FN)
"""
import re
import sys
from collections import defaultdict


def parse(path):
    names = {"ob": {}, "fl": {}, "fn": {}}
    kind_of = {"ob": "ob", "cob": "ob", "fl": "fl", "fi": "fl", "fe": "fl", "cfi": "fl", "cfl": "fl", "fn": "fn", "cfn": "fn"}
    cur = {"ob": "", "fl": "", "fi": "", "fn": "", "cob": "", "cfi": "", "cfn": ""}
    positions = ["line"]
    totals = None
    self_fn = defaultdict(int)       # (ob, fn) -> self Ir
    self_line = defaultdict(int)     # (file, line) -> self Ir
    calls = defaultdict(int)         # (caller fn, callee fn) -> calls
    total = 0
    pending_call = False
    last = []  # the previous position values, for callgrind's relative forms (+N, -N, *)
    for raw in open(path, encoding="utf-8", errors="replace"):
        line = raw.rstrip("\n")
        if not line or line.startswith("#"):
            continue
        m = re.match(r"^(ob|fl|fi|fe|fn|cob|cfi|cfl|cfn)=(?:\((\d+)\))?\s*(.*)$", line)
        if m:
            key, num, name = m.groups()
            table = names[kind_of[key]]
            if num is not None and name:
                table[num] = name
            value = table.get(num, name) if num is not None else name
            if key in ("fi", "fe"):
                cur["fi"] = value
            elif key == "fl":
                cur["fl"] = cur["fi"] = value
            elif key == "cfl":
                cur["cfi"] = value
            else:
                cur[key] = value
            if key == "fn":
                cur["cob"], cur["cfi"] = cur["ob"], cur["fi"]
            continue
        if line.startswith("positions:"):
            positions = line.split(":", 1)[1].split()
            continue
        if line.startswith("totals:") or line.startswith("summary:"):
            totals = int(line.split(":", 1)[1].split()[0])
            continue
        if line.startswith("calls="):
            n = int(line[6:].split()[0])
            calls[(base(cur["fn"]), base(cur["cfn"]))] += n
            pending_call = True
            continue
        if re.match(r"^[a-z]+:", line):
            continue
        if not re.match(r"^[0-9+\-*]", line):
            continue
        fields = line.split()
        npos = len(positions)
        if len(last) != npos:
            last = [0] * npos
        for i in range(min(npos, len(fields))):
            f = fields[i]
            if f == "*":
                v = last[i]
            elif f[0] in "+-":
                v = last[i] + int(f, 0)
            else:
                v = int(f, 0)
            last[i] = v
            fields[i] = str(v)
        cost = int(fields[npos]) if len(fields) > npos else 0
        if pending_call:  # the inclusive cost of the call above
            pending_call = False
            continue
        lineno = fields[positions.index("line")] if "line" in positions else "0"
        self_fn[(cur["ob"], base(cur["fn"]))] += cost
        self_line[(cur["fi"], lineno)] += cost
        total += cost
    return {"totals": totals, "total": total, "fn": self_fn, "line": self_line, "calls": calls}


def base(fn):
    return re.sub(r"'\d+$", "", fn)


def main():
    cmd = sys.argv[1]
    if cmd == "summary":
        p = parse(sys.argv[2])
        assert p["totals"] == p["total"], f"totals {p['totals']} != sum of cost lines {p['total']}"
        print(f"total={p['total']}")
    elif cmd == "compare":
        argv = sys.argv[2:]
        skip = {x.split("=", 1)[1] for x in argv if x.startswith("--skip-line=")}
        argv = [x for x in argv if not x.startswith("--skip-line=")]
        src, a, b, fns = argv[0], argv[1], argv[2], argv[3:]
        pa, pb = parse(a), parse(b)
        ok = True
        fa = {fn: v for (ob, fn), v in pa["fn"].items() if fn in fns}
        fb = {fn: v for (ob, fn), v in pb["fn"].items() if fn in fns}
        for fn in fns:
            mark = "ok" if fa.get(fn) == fb.get(fn) else "DIFF"
            ok &= mark == "ok"
            print(f"  {mark:4} fn   {fn:40} nfcgrind={fa.get(fn)} callgrind={fb.get(fn)}")
        la = {l: v for (fl, l), v in pa["line"].items() if fl.endswith(src)}
        lb = {l: v for (fl, l), v in pb["line"].items() if fl.endswith(src)}
        for l in sorted((set(la) | set(lb)) - skip, key=int):
            mark = "ok" if la.get(l) == lb.get(l) else "DIFF"
            ok &= mark == "ok"
            print(f"  {mark:4} line {src}:{l:<6} nfcgrind={la.get(l)} callgrind={lb.get(l)}")
        if len(fa) != len(fns) or not la:
            print("  no functions or lines of the program found")
            ok = False
        sys.exit(0 if ok else 1)
    elif cmd == "calls":
        p = parse(sys.argv[2])
        n = p["calls"].get((sys.argv[3], sys.argv[4]), 0)
        assert n == int(sys.argv[5]), f"{sys.argv[3]} -> {sys.argv[4]}: {n} calls, expected {sys.argv[5]}"
    elif cmd == "fn":
        p = parse(sys.argv[2])
        print(sum(v for (ob, fn), v in p["fn"].items() if fn == sys.argv[3]))


main()
