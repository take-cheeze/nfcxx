#!/usr/bin/env python3
"""Checks the count runs of tier.lua in which the C tier takes part (docs/notes/ast.md, "Counts per line", "The C tier").

    tier.py INTERP TIER JIT        INTERP, the NFCAST_COUNT_LINES file of a run with no tier; TIER, of one with NFCAST_TIER_COUNT=1 and
                                   the C tier at threshold 10; JIT, of one with NFCAST_JIT_COUNT and the JIT too
    tier.py db TIER DB             DB, tools/prof/prof2sql.c's import of TIER, keeps Ci in a column of its own
"""
import sqlite3
import sys


def read(path):
    """Returns ({(function, line): {event: count}}, the events, the desc: lines), and checks the totals."""
    rows, events, totals, desc, fn = {}, None, None, [], None
    for line in open(path):
        line = line.rstrip("\n")
        if line.startswith("events:"):
            events = line.split()[1:]
        elif line.startswith("desc:"):
            desc.append(line)
        elif line.startswith("totals:"):
            totals = [int(x) for x in line.split()[1:]]
        elif line.startswith("fn="):
            fn = line[3:]
        elif line[:1].isdigit():
            f = [int(x) for x in line.split()]
            assert (fn, f[0]) not in rows, (path, fn, line)
            rows[fn, f[0]] = dict(zip(events, f[1:]))
    assert totals == [sum(r[e] for r in rows.values()) for e in events], (path, totals)
    return rows, events, desc


MAIN = "main chunk"
V = 16  # a table value: a global, a field, an element
# (function, line): the bytes read and written, in every run. The lines that are missing have none.
BYTES = {
    ("function 'add'", 4): (100 * V, 0),
    ("local 'poly'", 6): (100 * 2 * V, 0),
    (MAIN, 10): (1000 * V, 0),
    (MAIN, 11): (500 * V, 0),                       # K > 2 for the even i only
    (MAIN, 14): (301 * V, 0),
    (MAIN, 15): ((300 + 14 + 300) * V, 0),          # K, K for the 14 multiples of 7 above 200, Z
    # down(n) reads Z n + 1 times and itself n times: 20 times down(100), and down(1) .. down(100) from line 35
    ("function 'down'", 17): ((20 * 201 + sum(2 * i + 1 for i in range(1, 101))) * V, 0),
    ("function 'even'", 18): (20 * 51 * V, 0),
    ("function 'odd'", 19): (20 * 50 * V, 0),
    (MAIN, 20): (20 * 2 * V, 0),
    ("local 'div'", 22): (41 * 10 * V, 0),          # 41 calls: the abandoned run is not counted
    ("local 'div'", 23): (41 * V, 0),
    (MAIN, 26): (2 * V, 0),
    ("local 'bits'", 29): (V, 0),
    ("local 'bits'", 30): (199 * V, 0),             # nor is the loop's
    (MAIN, 33): (2 * V, 0),
    (MAIN, 35): ((100 + 124) * V, (100 + 124) * V),  # the array grew at 5, 9, 17, 33 and 65: 4 + 8 + 16 + 32 + 64 elements copied
    ("local 'find'", 38): ((501 + 11) * V, 0),
    (MAIN, 41): (V, 0),
    (MAIN, 42): (0, V),
    (MAIN, 43): (0, V),
    ("method 'get'", 43): (100 * V, 0),
    (MAIN, 44): (100 * V, 0),
    (MAIN, 45): (V, 0),
}
# Lines that store globals: compared between the runs, without a figure (the AST interpreter does not count such a store,
# docs/notes/ast.md, "Counts per line").
STORES = {(MAIN, n) for n in (3, 4, 17, 18, 19)}
# The passes of compiled code with the tier at threshold 10: a loop is taken over after 10 iterations, a function compiled at its
# tenth call. A loop's are its iterations (at the loop's line), a function's its entries, tail calls included (at its first line).
PASSES = {
    (MAIN, 9): 990, (MAIN, 14): 290, (MAIN, 15): 290, (MAIN, 16): 90, (MAIN, 20): 10, (MAIN, 25): 30,
    ("function 'add'", 4): 90, ("local 'poly'", 5): 90, ("local 'find'", 37): 502,
    ("function 'down'", 17): 7161, ("function 'even'", 18): 1011, ("function 'odd'", 19): 991,
    ("local 'div'", 21): 38, ("local 'div'", 22): 399,
}


def nonzero(rows):
    return {k: (r["Dlb"], r["Dsb"]) for k, r in rows.items() if r["Dlb"] or r["Dsb"]}


def check_bytes(path, rows):
    got = nonzero(rows)
    for k in sorted((set(BYTES) | set(got)) - STORES):
        assert got.get(k) == BYTES.get(k), (path, k, got.get(k), BYTES.get(k))


def passes(rows):
    return {k: r["Ci"] for k, r in rows.items() if r["Ci"]}


if sys.argv[1] == "db":
    rows, _, _ = read(sys.argv[2])
    got = sqlite3.connect(sys.argv[3]).execute(
        "SELECT function, line, instructions, load_bytes, store_bytes, tier_passes, jit_instructions FROM ir_lines")
    assert {(r[0], r[1]): r[2:] for r in got} == {
        k: (r["Ir"], r["Dlb"], r["Dsb"], r["Ci"], None) for k, r in rows.items()}
    sys.exit(0)

plain = ["Ir", "Dlb", "Dsb", "Slb", "Ssb", "Du"]
interp, events, desc = read(sys.argv[1])
assert events == plain and not desc, (events, desc)
check_bytes(sys.argv[1], interp)

tier, events, desc = read(sys.argv[2])
assert events == plain + ["Ci"], events
assert len(desc) == 1 and desc[0].startswith("desc: Ir: omits"), desc
check_bytes(sys.argv[2], tier)
assert nonzero(tier) == nonzero(interp)
assert passes(tier) == PASSES, passes(tier)
# Ir stays node evaluations: a line does no more than with no tier, and the loop taken over at line 9 a hundredth
for k, r in tier.items():
    assert r["Ir"] <= interp.get(k, {"Ir": 0})["Ir"], (k, r)
assert tier[MAIN, 10]["Ir"] * 100 == interp[MAIN, 10]["Ir"], tier[MAIN, 10]

both, events, desc = read(sys.argv[3])
assert events == plain + ["Mi", "Ci"] and len(desc) == 1, (events, desc)
check_bytes(sys.argv[3], both)
assert nonzero(both) == nonzero(interp)
assert both[MAIN, 25]["Mi"] > 0 and passes(both)[MAIN, 9] == 990, both  # the JIT has a loop, the C tier those it refuses
