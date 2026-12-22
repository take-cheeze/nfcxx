#!/usr/bin/env python3
"""Checks the counts per line of a count build (docs/notes/ast.md, "Counts per line") of tests/ast/counts/*.lua, and of
jitbytes.lua the bytes of the count build and of the JIT's counters (docs/notes/ast.md, "JIT counts").

    lines.py ast FILE NODE_EVALS   the AST interpreter: the lines add up to State::stats.node_evals
    lines.py bytecode FILE         the bytecode interpreter: instructions per line, as luac -l places them
    lines.py bytes FILE            either interpreter on bytes.lua: the bytes read and written per line
    lines.py grow FILE             either interpreter on grow.lua: table growth, next's scan, pattern re-reads, ffi strings
    lines.py sql FILE OUTPUT       sql.lua (the SQL machine): per statement and instruction, against OUTPUT (sql.stats, sql.listing)
    lines.py jitinterp FILE        the AST interpreter on jitbytes.lua: the bytes per line
    lines.py jit FILE              NFCAST_JIT_COUNT on jitbytes.lua with NFCAST_TIER_THRESHOLD=100: the bytes per line of the loops
"""
import sys


def read(path):
    """Returns ({(function, line): count}, {line: (loaded, stored)})."""
    counts, traffic, total, fn = {}, {}, None, None
    call = False
    for line in open(path):
        line = line.strip()
        if line.startswith("calls=") or call:  # a call record of the JIT's file: not a cost of the line
            call = not call
        elif line.startswith("totals:"):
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
# written, and the merge sort's 672 placements, each into its buffer and back (two values read and two written). Line 3's array
# grows from 4 to 128 places, copying 4 + 8 + 16 + 32 + 64 = 124 values.
BYTES = {
    3: (124 * 16, 1600 + 124 * 16),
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


# grow.lua. Line 4: nine values stored, and the array copies 4 then 8 of them. Line 6: seven stores, and the hash grows from 4
# nodes (3 live) to 8, then from 8 (6 live) to 16: every old node read, the live ones written. Line 10: c[1], then 2 and 3 move
# from the hash part into the array. Lines 14, 15 and 17: an entry handed out is 32 bytes, an empty slot passed 16 (t has 2 of
# them, h 16 - 7 = 9). Line 21: the matcher's reads of gmatch, all charged to the `for`. Lines 24 to 30: the subject bytes the
# matcher reads, again after it backtracks ("a*b" on "aaaa": from each of the four starts the first 'a' is tried, the run of 'a's
# read, and then each of them again as 'b': 9 + 7 + 5 + 3); gsub also reads what it copies and writes its
# result. Lines 32 to 34: the C strings read and the strings made of them.
GROW = {
    4: (12 * 16, 9 * 16 + 12 * 16),
    6: ((4 + 8) * 32, 7 * 16 + (3 + 6) * 32),
    8: (0, 16),
    9: (0, 16),
    10: (2 * 16, 16 + 2 * 16),
    11: (0, 4 * 16),
    12: (0, 16),
    13: (0, 16),
    14: (16 + 2 * 32 + 2 * 16, 0),
    15: (16 + 7 * 32 + 9 * 16, 0),
    16: (16 + 32 + 2 * 16, 0),
    17: (16 + 2 * 32 + 2 * 16, 0),
    21: (32 + 6, 0),
    24: (32 + 24, 0),
    25: (32 + 1, 0),
    26: (32 + 4, 0),
    27: (32 + 6, 0),
    28: (32 + 5, 0),
    29: (32 + 9, 6),
    30: (32 + 4, 3),
    31: (32, 0),
    32: (48 + 5, 0),
    33: (48 + 5 + 3, 3),
    34: (64 + 3 + 3, 3 + 3),
    35: (16 * 4, 0),
}


# sql.lua: (opcode, statement, address + 1): (dispatched, read, written). t has 100 rows of a 10-byte name and x = 1 .. 100; u gets
# the names, through an ephemeral table because u has a trigger. Records of t: 4 header bytes, the name, and x in a byte (none for
# x = 1, a serial type of its own): 14 + 99 * 15 = 1499, plus 100 rowids of 8. Records of u and of the ephemeral table: 12, plus a
# rowid. The SELECT returns 50 rows of 8 + 10 + 8 bytes, and its array of rows grows from 4 to 64 places (60 values copied).
ADD = "INSERT INTO t(name, x) VALUES (?1, ?2)"
Q = "SELECT id, name, x + 1 FROM t WHERE x > ?1"
COPY = "INSERT INTO u SELECT name FROM t"
SQL_BYTES = {
    ("Insert", ADD, 8): (100, 0, 1499 + 800),
    ("Column", Q, 4): (100, 800, 0),
    ("Rowid", Q, 6): (50, 400, 0),
    ("Column", Q, 7): (50, 500, 0),
    ("Column", Q, 8): (50, 400, 0),
    ("ResultRow", Q, 10): (50, 60 * 16, 50 * 26 + 60 * 16),
    ("Column", COPY, 5): (100, 1000, 0),
    ("Insert", COPY, 13): (100, 0, 100 * 20),
    ("Column", COPY, 17): (100, 1000, 0),
    ("Insert", COPY, 20): (100, 0, 100 * 20),
    # the trigger's sub-program, 100 times: it reads c and the rowid of v's row, and writes a record of 2 bytes (c = 1) or 3, and
    # the rowid
    ("Program", COPY, 21): (100 + 1600, 100 * 16, (2 + 8) + 99 * (3 + 8)),
}


def sql(path, output):
    got, lines = {}, {}
    fn = fl = None
    for line in open(path):
        line = line.strip()
        if line.startswith("fl="):
            fl = line[3:]
        elif line.startswith("fn="):
            fn = line[3:]
        elif line[:1].isdigit():
            at, n, load, store = [int(x) for x in line.split()][:4]
            if fl == "sql":
                op, text = fn.split(" ", 1)
                got[op, text, at] = n, load, store
            else:
                lines[at] = load, store
    with_bytes = {k: v for k, v in got.items() if v[1:] != (0, 0)}
    assert with_bytes == SQL_BYTES, {k: (with_bytes.get(k), SQL_BYTES.get(k)) for k in with_bytes.keys() | SQL_BYTES.keys()
                                     if with_bytes.get(k) != SQL_BYTES.get(k)}
    # sql.lua lines 21 and 22: sql.blob copies three bytes, .bytes makes a string of them
    assert lines[21] == (2 * 16 + 3, 3) and lines[22] == (16 + 3, 3), (lines[21], lines[22])
    # the output is, per statement, "<native + generic + sub_steps> <sub_steps>" and its listing
    statements = []
    for line in open(output):
        f = line.split()
        if len(f) == 2:
            statements.append((int(f[0]), int(f[1]), {}))
        elif f:
            statements[-1][2][int(f[0])] = f[1]
    assert len(statements) == 3, len(statements)
    for text, (total, sub_steps, listing) in zip((ADD, Q, COPY), statements):
        mine = {at: (op, n) for (op, t, at), (n, _, _) in got.items() if t == text}
        assert sum(n for _, n in mine.values()) == total, (text, total, mine)
        assert all(listing[at - 1] == op for at, (op, _) in mine.items()), (text, mine, listing)
        if sub_steps:  # the trigger's instructions are the OP_Program's
            assert [n for op, n in mine.values() if op == "Program"] == [100 + sub_steps] and sub_steps == 1600, (sub_steps, mine)


# jitbytes.lua. The interpreter runs 1000 iterations of each loop. Line 6 and 7 store one element each. Line 17 reads a[k] 1000
# times and b[k] 950 times; line 22 reads two elements for 500 values of i and one for the other 500; line 25 reads the global id.
# Lines 5, 9 and 12 also grow arrays from 4 to 1024 places, copying 4 + 8 + ... + 512 = 1020 values (three arrays on line 5).
INTERP = {
    3: (0, 16),  # `function id` stores a global
    5: (3 * 16320, 3 * (16000 + 16320)),
    6: (0, 16),
    7: (0, 16),
    9: (16320, 16000 + 16320),
    12: (16000 + 16320, 16000 + 16320),
    13: (32000, 16000),
    17: (16000 + 950 * 16, 0),
    18: (16000, 0),
    22: (500 * 32 + 500 * 16, 0),
    25: (16000, 0),
    27: (48, 0),  # print, a[1000], c[1000]
}
# The machine code takes each loop over after 100 iterations, so it counts the other 900 as the interpreter does: 9/10 of the
# lines above without the growth, which the JIT's counters do not see (line 17: b[k] is read for every one of those). The stores of lines 9, 12 and 13 into growing arrays, the nil of
# line 18 and the float of line 22 are accesses the code leaves to the interpreter.
JIT = {
    5: (0, 3 * 14400),
    9: (0, 14400),
    12: (14400, 14400),
    13: (28800, 14400),
    17: (28800, 0),
    18: (14400, 0),
    22: (450 * 32 + 450 * 16, 0),
    25: (14400, 0),
}


def main():
    if sys.argv[1] == "sql":
        return sql(sys.argv[2], sys.argv[3])
    kind, (counts, traffic) = sys.argv[1], read(sys.argv[2])
    if kind in ("bytes", "grow", "jitinterp", "jit"):
        got = {at: t for at, t in traffic.items() if t != (0, 0)}
        want = {"bytes": BYTES, "grow": GROW, "jitinterp": INTERP, "jit": JIT}[kind]
        assert got == want, {at: (got.get(at), want.get(at)) for at in got.keys() | want.keys() if got.get(at) != want.get(at)}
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
