#!/usr/bin/env python3
"""Checks the counts per line of a count build (docs/notes/ast.md, "Counts per line") of tests/ast/counts/lines.lua.

    lines.py ast FILE NODE_EVALS   the AST interpreter: the lines add up to State::stats.node_evals
    lines.py bytecode FILE         the bytecode interpreter: instructions per line, as luac -l places them
"""
import sys


def read(path):
    counts, total, fn = {}, None, None
    for line in open(path):
        line = line.strip()
        if line.startswith("totals:"):
            total = int(line.split()[1])
        elif line.startswith("fn="):
            fn = line[3:]
        elif line[:1].isdigit():
            at, n = line.split()
            counts[fn, int(at)] = int(n)
    assert total == sum(counts.values()), (total, sum(counts.values()))
    return counts


def main():
    kind, counts = sys.argv[1], read(sys.argv[2])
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
