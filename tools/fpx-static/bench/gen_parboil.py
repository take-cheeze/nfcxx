"""Synthetic inputs in Parboil's formats for cutcp, sgemm and histo.

Parboil's own datasets come from its download page, behind a form, and are not mirrored;
these stand in for them so the programs run. They are not the paper's inputs, so
input-dependent exceptions (histo's MUFU.RSQ infinity in Table V) need not appear.

    python3 tools/fpx-static/bench/gen_parboil.py [DIR]   # default build/fpx/bench/parboil-datasets
"""

import math
import os
import random
import struct
import sys


def water_box(path, side=40.0, seed=1):
    """A cubic box of water at liquid density (0.0334 molecules per cubic angstrom), TIP3P
    charges, written as PQR ATOM records (cutcp reads x y z q from columns 6-9)."""
    rng = random.Random(seed)
    n = int(side ** 3 * 0.0334)
    with open(path, "w") as fh:
        k = 1
        for m in range(1, n + 1):
            ox, oy, oz = (rng.uniform(0, side) for _ in range(3))
            fh.write(f"ATOM  {k:5d}  OH2 TIP3 {m:5d} {ox:8.3f}{oy:8.3f}{oz:8.3f} -0.834 1.7682\n")
            k += 1
            for _ in range(2):
                th, ph = rng.uniform(0, math.pi), rng.uniform(0, 2 * math.pi)
                hx = ox + 0.9572 * math.sin(th) * math.cos(ph)
                hy = oy + 0.9572 * math.sin(th) * math.sin(ph)
                hz = oz + 0.9572 * math.cos(th)
                fh.write(f"ATOM  {k:5d}  H1  TIP3 {m:5d} {hx:8.3f}{hy:8.3f}{hz:8.3f}  0.417 0.2245\n")
                k += 1
    return 3 * n


def matrix(path, rows, cols, seed):
    """Parboil sgemm's text format: rows cols, then the values in column-major order."""
    rng = random.Random(seed)
    with open(path, "w") as fh:
        fh.write(f"{rows} {cols} ")
        fh.write(" ".join(f"{rng.uniform(-1, 1):.6f}" for _ in range(rows * cols)))
        fh.write("\n")


def histo_image(path, w=996, h=1040, hw=4096, hh=256, seed=3):
    """histo's binary format: img_width, img_height, histo_width, histo_height (uint32), then
    img_width*img_height bin indices, concentrated around the middle of the histogram."""
    rng = random.Random(seed)
    nbins = hw * hh
    with open(path, "wb") as fh:
        fh.write(struct.pack("<4I", w, h, hw, hh))
        vals = [min(nbins - 1, max(0, int(rng.gauss(nbins / 2, nbins / 16)))) for _ in range(w * h)]
        fh.write(struct.pack(f"<{len(vals)}I", *vals))


def main():
    root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
    d = sys.argv[1] if len(sys.argv) > 1 else os.path.join(root, "build", "fpx", "bench", "parboil-datasets")
    for sub in ("cutcp", "sgemm", "histo"):
        os.makedirs(os.path.join(d, sub), exist_ok=True)
    n = water_box(os.path.join(d, "cutcp", "watbox.pqr"))
    matrix(os.path.join(d, "sgemm", "matrix1.txt"), 1024, 1024, 1)
    matrix(os.path.join(d, "sgemm", "matrix2t.txt"), 1024, 1024, 2)
    histo_image(os.path.join(d, "histo", "img.bin"))
    print(f"{d}: cutcp {n} atoms, sgemm 1024^3, histo 996x1040 into 4096x256")


if __name__ == "__main__":
    main()
