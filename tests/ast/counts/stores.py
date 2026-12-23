#!/usr/bin/env python3
"""stores.py COUNTS: checks the bytes per line of stores.lua, the same for the AST and the bytecode interpreter."""
import sys

V = 16  # a table value: a global, a field, an element
# line: the bytes read and written (X, Y: globals; a, b: locals, which are free)
WANT = {
    3: (0, V),
    4: (0, 10 * V),
    7: (0, 2 * V),
    8: (0, 2 * V),       # t[1] and Y
    9: (0, 20 * V),
    10: (2 * V, 2 * V),
    11: (V, 2 * V),      # f is read; X takes the missing second value, nil
}


def main():
    got, events = {}, None
    for line in open(sys.argv[1]):
        if line.startswith("events:"):
            events = line.split()[1:]
        elif line[:1].isdigit():
            f = [int(x) for x in line.split()]
            row = dict(zip(events, f[1:]))
            load, store = got.get(f[0], (0, 0))
            got[f[0]] = (load + row["Dlb"], store + row["Dsb"])
    # the store of `function f() end` (line 5)
    assert got[5] == (0, V), got[5]
    assert got.get(6, (0, 0)) == (0, 0), got[6]
    for line, want in WANT.items():
        assert got.get(line) == want, (line, got.get(line), want)


main()
