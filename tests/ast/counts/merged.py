#!/usr/bin/env python3
"""Checks a merged count run of merged.lua (docs/notes/ast.md, "Counts per line").

    merged.py INTERP MERGED JIT
    merged.py db MERGED DB         DB, tools/prof/prof2sql.c's import of MERGED, keeps Ir and Mi in columns of their own

INTERP is the NFCAST_COUNT_LINES file of a run with no tier, MERGED that of a run with NFCAST_JIT_COUNT too and the JIT on, and JIT
that second run's NFCAST_JIT_COUNT file.
"""
import sqlite3
import sys


def read(path):
    """Returns ({line: {event: count}}, the events), summed over the functions, and checks the totals."""
    rows, events, totals, call = {}, None, None, False
    for line in open(path):
        line = line.strip()
        if line.startswith("events:"):
            events = line.split()[1:]
        elif line.startswith("totals:"):
            totals = [int(x) for x in line.split()[1:]]
        elif line.startswith("calls=") or call:  # a call record of the JIT's file: not a cost of the line
            call = not call
        elif line[:1].isdigit():
            f = [int(x) for x in line.split()]
            row = rows.setdefault(f[0], dict.fromkeys(events, 0))
            for name, n in zip(events, f[1:]):
                row[name] += n
    assert totals == [sum(r[e] for r in rows.values()) for e in events], (path, totals)
    return rows, events


# The bytes of every line, in both count builds' files: a table value is 16 bytes. Line 9 fills four tables (and they grow),
# line 29's array grows too.
BYTES = {
    4: (0, 16), 5: (0, 16),  # `function` stores a global
    7: (65280, 129280), 8: (0, 16), 9: (0, 16), 12: (32000, 16000), 13: (16000, 16000), 16: (32000, 0), 19: (16000, 0),
    21: (32000, 0), 26: (16000, 0), 29: (32320, 32320), 32: (32000, 0), 35: (48000, 0), 37: (48, 0),
}
# Lines 12 to 29 are in loops the machine code takes over after 100 iterations: the interpreter's node evaluations are those of
# the first 100 and of the parts it is left with. Lines 32 and 35 are in loops a merged run does not compile (it cannot tell which
# of the accesses before the exit have run), so the interpreter runs all of them.
NODES = {12: 1110, 13: 606, 16: 2131, 19: 602, 21: 1605, 22: 304, 26: 1310, 29: 6100, 32: 15508, 35: 18313}
MACHINE = (12, 13, 16, 19, 21, 22, 26, 29)  # the lines with machine instructions
REFUSED = (32, 35)


def database(path, db):
    rows, _ = read(path)
    got = sqlite3.connect(db).execute(
        "SELECT line, SUM(instructions), SUM(jit_instructions), SUM(load_bytes), SUM(store_bytes) FROM ir_lines GROUP BY line")
    got = {at: tuple(v) for at, *v in got}
    want = {at: (r["Ir"], r["Mi"], r["Dlb"], r["Dsb"]) for at, r in rows.items()}
    assert got == want, {at: (got.get(at), want.get(at)) for at in got.keys() | want.keys() if got.get(at) != want.get(at)}


def main():
    if sys.argv[1] == "db":
        return database(sys.argv[2], sys.argv[3])
    (a, ea), (b, eb), (j, _) = [read(p) for p in sys.argv[1:4]]
    assert ea == "Ir Dlb Dsb Slb Ssb Du".split() and eb == ea + ["Mi"], (ea, eb)
    for rows in (a, b):
        got = {at: (r["Dlb"], r["Dsb"]) for at, r in rows.items() if (r["Dlb"], r["Dsb"]) != (0, 0)}
        assert got == BYTES, {at: (got.get(at), BYTES.get(at)) for at in got.keys() | BYTES.keys() if got.get(at) != BYTES.get(at)}
    got = {at: b[at]["Ir"] for at in NODES}
    assert got == NODES, got
    # the machine instructions are the JIT's file's, line by line, for the loops compiled beside the line counts
    for at, r in b.items():
        if at in MACHINE:
            assert r["Mi"] == j[at]["Ir"] > 0, (at, r["Mi"], j.get(at))
    for at in REFUSED:
        assert b[at]["Mi"] == 0 and j[at]["Ir"] > 0, (at, b[at], j.get(at))


if __name__ == "__main__":
    main()
