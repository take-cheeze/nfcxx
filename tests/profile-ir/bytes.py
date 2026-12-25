"""The byte events of --profile-ir (NFCXX_PROFILE_IR_BYTES) on tests/profile-ir/bytes.c, against the counts worked out by hand.

  bytes.py SRC PROFILE [CACHEGRIND]

Dlb and Dsb are compared per source line, the lines found by their text. With CACHEGRIND (valgrind --tool=cachegrind
--cache-sim=yes of a -g build of the same source) each kernel line's accesses (Dr, Dw) times its access width must be the
same, plus at most a few stack accesses (the two builds need not spill alike); bulk calls run in libc and are left out.
"""
import sys
from collections import defaultdict

N, M = 10000, 100
# text on the line: (bytes loaded, bytes stored, access width for cachegrind or None), or several of them, one for each form of the code
KERNELS = {
    "double sum(": (8 * N, 0, 8),
    # y[i] and x[i] in vectors of 16 bytes, and once the vector of k; or (QBE) one by one, and the constant k, which the copy
    # inlined into main reloads from the constant pool
    "void saxpy(": [(2 * 4 * N + 16, 4 * N, 16), (3 * 4 * N, 4 * N, 4)],
    "s += a[i * n + k] * b[k * n + j];": (2 * 8 * M**3, 0, 8),
    "c[i * n + j] = s;": (0, 8 * M**2, 8),
    # 16 bytes at a time, and once the vector of ones; or one by one
    "void bytes_set(": [(16, N, 16), (0, N, 1)],
    "void bulk_copy(": (8 * N, 8 * N, None),
    "void bulk_move(": (N, N, None),
    "void bulk_set(": (0, 3 * N, None),
}


def read(path, src):
    """line -> {event: cost}, the calls' inclusive lines left out"""
    events, out, fl, call = [], defaultdict(lambda: defaultdict(int)), "", False
    names = {}
    for raw in open(path, encoding="utf-8", errors="replace"):
        line = raw.strip()
        if line.startswith("events:"):
            events = line.split()[1:]
        elif line.startswith(("fl=", "fi=", "fe=")):
            key, _, name = line[3:].partition(" ")
            if key.startswith("(") and name:
                names[key] = name
            fl = names.get(key, line[3:])
        elif line.startswith("calls="):
            call = True
        elif line[:1].isdigit():
            fields = line.split()
            if call:
                call = False
            elif fl.endswith(src):
                for event, v in zip(events, fields[1:]):
                    out[int(fields[0])][event] += int(v)
    return events, out


def main():
    src, prof = sys.argv[1], sys.argv[2]
    text = open(src, encoding="utf-8").read().splitlines()
    events, got = read(prof, src)
    assert events == ["Ir", "Dlb", "Dsb", "Slb", "Ssb", "Du"], events
    cg = read(sys.argv[3], src)[1] if len(sys.argv) > 3 else None
    ok = True
    for key, forms in KERNELS.items():
        (ln,) = [i + 1 for i, t in enumerate(text) if key in t]
        row = got[ln]
        forms = forms if isinstance(forms, list) else [forms]
        load, store, width = next((f for f in forms if (row["Dlb"], row["Dsb"]) == f[:2]), forms[0])
        good = (row["Dlb"], row["Dsb"], row["Du"]) == (load, store, 0)
        report = f"line {ln:3} load {row['Dlb']:>9} (hand {load:>9}) store {row['Dsb']:>7} (hand {store:>7})"
        if cg is not None and width:
            r, w = cg[ln]["Dr"] * width, cg[ln]["Dw"] * width
            good &= 0 <= r - row["Dlb"] <= 64 and 0 <= w - row["Dsb"] <= 64
            report += f" cachegrind {r:>9} {w:>7}"
        print(f"  {'ok ' if good else 'BAD'} {report}")
        ok &= good
    sys.exit(0 if ok else 1)


main()
