#!/usr/bin/env python3
"""gemm_fuse64: fuse the closed compiler's 64-bit multiply-adds in cl_gemm's u64 kernel (docs/notes/pvr-probe.md, D11).

  gemm_fuse64.py U64.bin OUT.bin [--nomac] [--usc-splice PATH]

U64.bin is `cl_gemm -t u64 -dump DIR`'s u64.bin (4x4 tile). For `s += (ulong)a * b` the compiler emits two
groups: an unsigned imadd32 with two destinations (the 64-bit product, lo and hi), then an add64 of the
product and the running sum. The USC's madd64 does both, `s0 * s1 + {s2, s3}`, so this script:

  1. Finds the inner K loop: the first backward branch in the kernel body (found as gemm_splice.py does).
  2. Decodes every group of the loop with usc-splice. yakogl has no encoding for add64 (int32_64 op 1), but
     madd64 (op 3) has the same layout, so add64 groups are read with their op byte changed. add64 reads
     {s0 hi, s1 lo} + {s2 hi, s3 lo}; a load (ld_immbl) writes its data to s3 .. s3 + burstlen - 1.
  3. Fuses each add64 with the product it reads: the op becomes madd64, s0 and s1 become the product's
     multiplicands, and the running sum moves to s2/s3 if it was in s0/s1 (usc-splice `smap=`, which
     widens a source form when a register doesn't fit it). A pair isn't fused if a multiplicand is
     overwritten in between (none is, in the 4x4 kernel), and the script stops if a product it drops has
     any other reader.
  4. Writes the shorter loop in place, moves the loop's branch to its new end, and branches from there
     over the bytes left at the end of the old loop.

--nomac also leaves out the fused groups, so the loop only loads (its result is wrong): the time it takes
is what the loads alone cost.
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gemm_splice import ANCHOR, group  # noqa: E402

BANK = {"temp": "r", "vtxin": "vi", "special": "sp", "shared": "sh", "coeff": "c", "internal": "i"}


def die(msg):
    sys.exit("gemm_fuse64: " + msg)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("u64")
    ap.add_argument("out")
    ap.add_argument("--nomac", action="store_true", help="leave out the multiply-adds (timing only)")
    here = os.path.dirname(os.path.abspath(__file__))
    ap.add_argument("--usc-splice", default=os.path.join(here, "../../build/usc-splice-target/release/usc-splice"))
    a = ap.parse_args()
    tmp = tempfile.mkdtemp(prefix="gemm_fuse64.")
    try:
        run(a, tmp)
    finally:
        shutil.rmtree(tmp)


def run(a, tmp):

    def dec(b):
        """(instructions, sources by slot, written registers) of one group."""
        f = os.path.join(tmp, "g.bin")
        open(f, "wb").write(b)
        r = subprocess.run([a.usc_splice, "list", f, "--at", "0", "--len", str(len(b))], capture_output=True, text=True)
        if r.returncode:
            die("usc-splice list: " + r.stderr.strip())
        srcs = {int(n): BANK[x] + y for n, x, y in re.findall(r"sb(\d)=(\w+) s\1=(\d+)", r.stdout)}
        dsts = [BANK[x] + y for _, x, _, y in re.findall(r"db(\w)=(\w+) d(\w)=(\d+)", r.stdout)]
        ld = re.search(r"ld_immbl .*burstlen=(\d+)", r.stdout)
        if ld:
            m = re.match(r"([a-z]+)(\d+)", srcs[3])
            dsts += [f"{m.group(1)}{int(m.group(2)) + n}" for n in range(int(ld.group(1)))]
        return re.findall(r"instr: (\S+) \[\d+B\]([^\n]*)", r.stdout), srcs, dsts

    d = bytearray(open(a.u64, "rb").read())
    at = d.find(ANCHOR)
    if at < 0:
        die("no coefficient-index table: not a cl_gemm binary")
    o = at + len(ANCHOR)
    while d[o] == 0:
        o += 1
    gs = []
    while o < len(d) - 2 and len(gs) < 20000:
        s, k = group(d, o)
        gs.append((o, s, k))
        o += s
    # The inner loop: the first backward branch (an 8-byte control group, ctrlop 0).
    for x, s, k in gs:
        if k == "control" and s == 8 and (d[x + 2] >> 1) & 15 == 0 and struct.unpack_from("<i", d, x + 4)[0] < 0:
            br, start = x, x + struct.unpack_from("<i", d, x + 4)[0]
            break
    else:
        die("no backward branch")

    G = []
    for x, s, k in gs:
        if not start <= x < br:
            continue
        g = bytes(d[x:x + s])
        add = k == "main" and g[2] == 0xE1  # int32_64, op add64
        t = bytearray(g)
        if add:
            t[2] = 0xE3  # read as madd64: same layout
        ins, sr, ds = dec(bytes(t)) if k == "main" else ([], {}, [])
        names = [n for n, _ in ins]
        m32 = names == ["int32_64"] and "madd32" in ins[0][1] and len(ds) == 2
        G.append(dict(o=x, s=s, add=add, t=bytes(t), sr=sr, ds=ds, m32=m32))

    # Decide. live: products not yet overwritten, (lo, hi) -> index of their imadd32.
    live, fuse, drop = {}, {}, set()
    for i, g in enumerate(G):
        if g["add"]:
            sr = g["sr"]
            for key in ((sr[1], sr[0]), (sr[3], sr[2])):
                p = live.get(key)
                if p is None:
                    continue
                ma, mb = G[p]["sr"][0], G[p]["sr"][1]
                if any(r in (ma, mb) for j in range(p + 1, i) for r in G[j]["ds"]):
                    continue
                fuse[i] = (key, ma, mb)
                drop.add(p)
                break
        for key in [q for q in live if set(q) & set(g["ds"])]:
            del live[key]
        if g["m32"]:
            live[(g["ds"][0], g["ds"][1])] = i
    for p in sorted(drop):
        lo, hi = G[p]["ds"]
        for i in range(p + 1, len(G)):
            read = ({lo, hi} & set(G[i]["sr"].values())) - set(G[i]["ds"])  # a group reads before it writes
            if read and not (i in fuse and fuse[i][0] == (lo, hi)):
                die(f"the product at +0x{G[p]['o'] - start:x} has another reader at +0x{G[i]['o'] - start:x}")
            if {lo, hi} & set(G[i]["ds"]):
                break

    out = []
    for i, g in enumerate(G):
        if i in drop or (i in fuse and a.nomac):
            continue
        if i not in fuse:
            out.append(bytes(d[g["o"]:g["o"] + g["s"]]))
            continue
        (lo, hi), ma, mb = fuse[i]
        sr = g["sr"]
        m = {sr[0]: ma, sr[1]: mb}
        if (sr[1], sr[0]) != (lo, hi):  # the running sum was in s0/s1
            m.update({sr[2]: sr[0], sr[3]: sr[1]})
        mp = ",".join(f"{x}:{y}" for x, y in m.items() if x != y)
        f = os.path.join(tmp, "f.s")
        open(f, "w").write(".hex " + g["t"].hex(" ") + (f" smap={mp}" if mp else "") + "\n")
        r = subprocess.run([a.usc_splice, "asm", f], capture_output=True, text=True)
        if r.returncode:
            die("usc-splice asm: " + r.stderr.strip())
        out.append(bytes.fromhex(" ".join(re.findall(r"^\s+\.hex ([0-9a-f ]+)$", r.stdout, re.M))))
    code = b"".join(out)
    p = start + len(code)
    back = bytearray(d[br:br + 8])
    struct.pack_into("<i", back, 4, start - p)
    over = bytes.fromhex("04806000") + struct.pack("<i", (br + 8) - (p + 8))
    new = code + bytes(back) + over
    if len(new) > br + 8 - start:
        die("the fused loop is longer than the old one")
    d[start:start + len(new)] = new
    d[start + len(new):br + 8] = bytes(br + 8 - start - len(new))
    open(a.out, "wb").write(d)
    print(f"loop 0x{start:x}..0x{br + 8:x}: fused {len(fuse)} of {sum(g['m32'] for g in G)} products; "
          f"{len(G)} -> {len(out)} groups, {br - start} -> {len(code)} bytes" + (" (no multiply-adds)" if a.nomac else ""))


if __name__ == "__main__":
    main()
