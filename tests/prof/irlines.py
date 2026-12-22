"""Checks ir_lines as tools/prof/prof2sql.c stores it (tests/prof/sqlite.sh).

  irlines.py DB SRC BYTES_CG PLAIN_CG

Runs 1 and 2 are the two files alone, run 3 a --profile run with BYTES_CG added.
"""
import sqlite3
import sys

COLUMNS = "instructions, load_bytes, store_bytes, stack_load_bytes, stack_store_bytes, unsized"


def totals(path):
    for line in open(path):
        if line.startswith("totals:"):
            return [int(v) for v in line.split()[1:]]
    raise AssertionError("no totals in " + path)


def main():
    db, src, with_bytes, plain = sqlite3.connect(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4]
    sums = ", ".join("SUM(%s)" % c for c in COLUMNS.split(", "))

    def stored(run):
        return list(db.execute("SELECT %s FROM ir_lines WHERE run_id = ?" % sums, (run,)).fetchone())

    # every cost of the file is stored once: the call lines (inclusive estimates) are not
    assert stored(1) == totals(with_bytes), (stored(1), totals(with_bytes))
    assert stored(2) == totals(plain) + [None] * 5, (stored(2), totals(plain))
    assert stored(3) == stored(1), stored(3)
    # a kernel's line, found by its text: the sum of 10000 doubles
    line = [i + 1 for i, t in enumerate(open(src)) if t.startswith("double sum(")][0]
    row = db.execute("SELECT SUM(load_bytes), SUM(store_bytes) FROM ir_lines"
                     " WHERE run_id = 1 AND file LIKE '%bytes.c' AND line = ?", (line,)).fetchone()
    assert row == (80000, 0), row
    names = {r[0] for r in db.execute("SELECT function FROM ir_lines WHERE run_id = 1")}
    assert "main" in names, names
    events = dict(db.execute("SELECT run_id, events FROM runs").fetchall())
    assert events[1] == 0 and events[2] == 0 and events[3] > 0, events
    assert db.execute("SELECT COUNT(*) FROM sites WHERE run_id = 3").fetchone()[0] > 0
    assert db.execute("SELECT COUNT(*) FROM sites WHERE run_id < 3").fetchone()[0] == 0
    print("  ir_lines: ok")


main()
