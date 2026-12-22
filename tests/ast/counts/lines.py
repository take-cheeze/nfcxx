#!/usr/bin/env python3
"""Checks the counts per line of a count build (docs/notes/ast.md, "Counts per line") of tests/ast/counts/lines.lua and bytes.lua.

    lines.py ast FILE NODE_EVALS   the AST interpreter: the lines add up to State::stats.node_evals
    lines.py bytecode FILE         the bytecode interpreter: instructions per line, as luac -l places them
    lines.py bytes FILE            either interpreter on bytes.lua: the bytes read and written per line
"""
import sys


def read(path):
    """Returns ({(function, line): count}, {line: (loaded, stored)})."""
    counts, traffic, total, fn = {}, {}, None, None
    for line in open(path):
        line = line.strip()
        if line.startswith("totals:"):
            total = int(line.split()[1])
        elif line.startswith("fn="):
            fn = line[3:]
        elif line[:1].isdigit():
            at, n, load, store = [int(x) for x in line.split()][:4]
            counts[fn, at] = n
            lb, sb = traffic.get(at, (0, 0))
            traffic[at] = lb + load, sb + store
    assert total == sum(counts.values()), (total, sum(counts.values()))
    return counts, traffic


# bytes.lua, a table value being 16 bytes and a global or a field one value read. Line 7 sorts 100 values: 100 read, 100
# written, and the merge sort's 672 placements, each into its buffer and back (two values read and two written).
BYTES = {
    3: (0, 1600),
    5: (1600, 0),
    6: (16 + 1600, 0),
    7: (32 + 1600 + 672 * 32, 1600 + 672 * 32),
    8: (32 + 1000, 1000),
    9: (32 + 1000, 1000),
    10: (2000, 2000),
    11: (32 + 1600, 16 + 1600),
    12: (32 + 3 * 16 + 6, 3 * 16 + 6),
    13: (32 + 1002, 0),
    14: (32, 0),
}


def main():
    kind, (counts, traffic) = sys.argv[1], read(sys.argv[2])
    if kind == "bytes":
        got = {at: t for at, t in traffic.items() if t != (0, 0)}
        assert got == BYTES, got
        return
    by_line = {}
    for (_, at), n in counts.items():
        by_line[at] = by_line.get(at, 0) + n
    if kind == "ast":
        assert sum(counts.values()) == int(sys.argv[3]), (sum(counts.values()), sys.argv[3])
        # the body of the triangular loop runs 5050 times, `return x + x` 3000 times (inlined or not, at its own line)
        assert counts["local 'twice'", 3] >= 3000 and by_line[16] >= 3 * 5050, by_line
    else:
        # ADD, RETURN1 per call of twice; ADDI for b = b + 1 (the MMBIN after each is skipped, not run)
        assert counts["function <lines.lua:2>", 3] == 6000, counts
        assert by_line[16] == 5050 and by_line[11] == 4 * 3000 and by_line[6] + by_line[7] == 57, by_line


if __name__ == "__main__":
    main()
