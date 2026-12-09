#!/usr/bin/env python3
"""gemm_splice: put a pco-compiled (Mesa) compute body into cl_gemm's closed-driver OpenCL binary
(docs/notes/pvr-probe.md, section D10).

  gemm_splice.py DONOR.bin MESA.bin OUT.bin --map MAP [--usc-splice PATH]

DONOR.bin is `cl_gemm -t f32 -pad 6 -dump DIR`'s f32.bin (or another dump with the same shape); MESA.bin is
`pco_cs`'s USC code (`-o`) for pco-cs/examples/gemm_i8.comp. MAP renames Mesa's input registers to the
donor's, in usc-splice's `.hex ... map=` syntax (see D10 for how the donor's were found).

What it does:
  1. Finds the donor's main program (after the coefficient-index table 8, 9, 10 that precedes the code)
     and walks its groups by header length only: yakogl can't decode some of the closed compiler's
     bitwise groups, so nothing here needs a full decode.
  2. The preamble's first branch goes to the cndend that closes the kernel body (its target is checked to
     be a cnd group). The body starts after the last bitwise group before the next control group: the
     shifts that leave n0 = 4 * global_id(0) and m0 = 4 * global_id(1) in temporaries.
  3. Lists MESA.bin with usc-splice, drops its final end-of-program nop, renames the registers with MAP
     (usc-splice asm, which keeps every group's size), and writes the result over the start of the
     donor's body, followed by a relative branch to the donor's cndend. The rest of the old body stays
     but is never reached.
  4. Raises the two temporary-register counts in the donor's header to what the spliced code uses.
The body must fit: Mesa's code is about 3.4 times the closed compiler's, hence the padded donor.
"""
import argparse
import os
import re
import struct
import subprocess
import sys
import tempfile

ANCHOR = bytes.fromhex("08000000090000000a000000")  # coefficient indices of the group ID, before the code
TEMPS_AT = (-2179, -2175)  # two u32 temporary-register counts, relative to ANCHOR (found by comparing dumps)


def group(d, o):
    """(size, kind) of the group at o, from its header alone."""
    n = d[o] & 15
    size = (n or 16) * 2
    if not d[o + 1] & 0x80:
        return size, "main"  # main_brief: 2-byte header
    return size, {0: "main", 1: "?", 2: "bitwise", 3: "control"}[(d[o + 2] >> 5) & 3]


def die(msg):
    sys.exit("gemm_splice: " + msg)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("donor")
    ap.add_argument("mesa")
    ap.add_argument("out")
    ap.add_argument("--map", required=True, help="register renames, e.g. sh0:sh4,sh12:sh0,sh14:r60")
    here = os.path.dirname(os.path.abspath(__file__))
    ap.add_argument("--usc-splice", default=os.path.join(here, "../../build/usc-splice-target/release/usc-splice"))
    a = ap.parse_args()

    d = bytearray(open(a.donor, "rb").read())
    at = d.find(ANCHOR)
    if at < 0 or d.find(ANCHOR, at + 1) >= 0:
        die("the coefficient-index table isn't in the donor exactly once")
    temps = [struct.unpack_from("<I", d, at + t)[0] for t in TEMPS_AT]
    if temps[0] != temps[1] or not 0 < temps[0] < 256:
        die(f"unexpected temporary-register counts {temps}")
    o = at + len(ANCHOR)
    while d[o] == 0:
        o += 1
    groups = []
    while o < len(d) - 2 and len(groups) < 20000:
        s, k = group(d, o)
        groups.append((o, s, k))
        o += s
    # The preamble's branch: the first control group whose op is a branch (ctrlop 0), with a 4-byte offset.
    i = next((n for n, (x, s, k) in enumerate(groups)
              if k == "control" and s == 8 and (d[x + 2] >> 1) & 15 == 0 and d[x + 3] != 0), None)
    if i is None:
        die("no preamble branch")
    br_at = groups[i][0]
    end = br_at + struct.unpack_from("<i", d, br_at + 4)[0]
    if d[end:end + 3] != bytes.fromhex("448267"):
        die(f"the preamble branch goes to 0x{end:x}, not to a cnd group ({d[end:end + 8].hex(' ')})")
    j = next(n for n in range(i + 1, len(groups)) if groups[n][2] == "control")
    last_bw = max((n for n in range(i + 1, j) if groups[n][2] == "bitwise"), default=None)
    if last_bw is None:
        die("no bitwise group between the preamble branch and the body's first control group")
    start = groups[last_bw][0] + groups[last_bw][1]
    room = end - start

    # Mesa's program, renamed.
    lst = subprocess.run([a.usc_splice, "list", a.mesa, "--at", "0"], capture_output=True, text=True)
    if lst.returncode:
        die("usc-splice list: " + lst.stderr.strip())
    hexes = re.findall(r"^\s+\.hex ([0-9a-f ]+)$", lst.stdout, re.M)
    tail = bytes.fromhex(hexes[-1])
    if not (len(tail) >= 3 and (tail[2] >> 5) & 3 == 3 and (tail[2] >> 1) & 15 == 7 and tail[2] & 0x80):
        die(f"Mesa's program doesn't end with an end-of-program nop ({tail.hex(' ')})")
    hexes = hexes[:-1]
    with tempfile.NamedTemporaryFile("w", suffix=".s", delete=False) as f:
        for h in hexes:
            f.write(f".hex {h} map={a.map}\n")
        src = f.name
    asm = subprocess.run([a.usc_splice, "asm", src], capture_output=True, text=True)
    os.unlink(src)
    if asm.returncode:
        die("usc-splice asm: " + asm.stderr.strip())
    code = b"".join(bytes.fromhex(h) for h in re.findall(r"^\s+\.hex ([0-9a-f ]+)$", asm.stdout, re.M))
    if len(code) != sum(len(h.split()) for h in hexes):
        die("renaming changed the code's size")
    used = [int(r) for r in re.findall(r"=temp [sd][0-9N]=(\d+)", asm.stdout)]
    need = max(used) + 1
    if len(code) + 8 > room:
        die(f"{len(code)} bytes of code and a branch don't fit in the donor's body ({room} bytes)")

    d[start:start + len(code)] = code
    p = start + len(code)
    d[p:p + 8] = bytes.fromhex("04806000") + struct.pack("<i", end - p)
    for t in TEMPS_AT:
        struct.pack_into("<I", d, at + t, max(temps[0], need))
    open(a.out, "wb").write(d)
    print(f"donor body 0x{start:x}..0x{end:x} ({room} bytes, {temps[0]} temporaries); "
          f"Mesa code {len(code)} bytes ({len(hexes)} groups, {need} temporaries) + branch at 0x{p:x}; "
          f"temporaries now {max(temps[0], need)}")


if __name__ == "__main__":
    main()
