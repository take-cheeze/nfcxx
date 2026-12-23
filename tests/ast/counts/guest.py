#!/usr/bin/env python3
"""Checks the bytes of a count build (docs/notes/ast.md, "Counts per line") that lines.py does not: what an embedding program
reports, and the SQL machine's keys, built-in functions, deletes and sub-programs.

    guest.py host FILE         guest.cpp: the bytes its natives and host objects report, per script line
    guest.py sql FILE OUTPUT   guest_sql.lua: per statement and instruction, against OUTPUT (sql.stats, sql.listing)
"""
import sys


def read(path):
    """Returns [(file, function, line, dispatched, loaded, stored)]."""
    rows, fl, fn = [], None, None
    for line in open(path):
        line = line.strip()
        if line.startswith("fl="):
            fl = line[3:]
        elif line.startswith("fn="):
            fn = line[3:]
        elif line[:1].isdigit():
            rows.append((fl, fn) + tuple(int(x) for x in line.split())[:4])
    return rows


# guest.cpp, a global or a field looked up being 16 bytes. Line 2 runs twice: consume and its two bytes. Line 4: the same with five.
# Line 5: each, and the 100 and 10 it reports after calling f twice (the caller's line, not f's). Line 6: sink, the method, the
# three bytes it stores. Line 7: sink twice, the two field accesses (a read, a write) and the eight bytes the host reports for each.
# Line 9, three times: consume and seven bytes. Line 12, fifty times: tap and the eight bytes it reports; line 16, fifty times: K.
# The same with the C tier counting (NFCAST_TIER_COUNT=1). What main() reports with no script running is dropped.
HOST = {
    2: (2 * (16 + 2), 0),
    4: (16 + 5, 0),
    5: (16 + 100, 10),
    6: (2 * 16, 3),
    7: (3 * 16 + 8, 16 + 8),
    9: (3 * (16 + 7), 0),
    12: (50 * (16 + 8), 0),
    16: (50 * 16, 0),
}

# guest_sql.lua: per statement, {(opcode, address + 1): (read, written)}, every instruction with bytes. A value is its length or 8.
# The keys a seek is given count, not what the b-tree reads to find them. upper, lower, hex, replace, quote, concat, concat_ws (not
# the separator), length, sum, total, avg, group_concat and string_agg read their arguments; substr, count and max count nothing.
# Delete writes the record it removes and its rowid.
AGG = ("SELECT sum(x), total(x), avg(x), count(x), group_concat(name, '--'), string_agg(name, ''), max(name) FROM t")
FUNCS = ("SELECT upper(name), length(name), substr(name, 1, 1), lower(name), hex(name), replace(name, 'b', 'BB'), "
         "concat(name, x), concat_ws('--', name, x), quote(name) FROM t WHERE id = ?1")
# the values: name 'abcd', x 1000
FUNC_COLUMNS = {5: 4, 7: 4, 9: 4, 11: 4, 13: 4, 15: 4, 17: 4, 18: 8, 20: 4, 21: 8, 23: 4}
SQL = {
    "rowid": ("SELECT x FROM t WHERE id = ?1", {
        ("SeekRowid", 4): (8, 0), ("Column", 5): (8, 0), ("ResultRow", 6): (0, 8)}),
    # 10 entries: SeekGE stands on the first, IdxGT compares the other nine; the array of rows copies 4 then 8 values
    "index": ("SELECT id FROM t WHERE name = ?1", {
        ("SeekGE", 6): (4, 0), ("IdxGT", 7): (9 * 4, 0), ("IdxRowid", 8): (10 * 8, 0),
        ("ResultRow", 9): (12 * 16, 10 * 8 + 12 * 16)}),
    # the results: ABCD, 4, a, abcd, 61626364, aBBcd, abcd1000, abcd--1000, 'abcd'
    "functions": (FUNCS, dict(
        [(("SeekRowid", 4), (8, 0))] + [(("Column", at), (n, 0)) for at, n in FUNC_COLUMNS.items()] +
        [(("Function", at), (n, 0)) for at, n in {6: 4, 8: 4, 12: 4, 14: 4, 16: 4, 19: 4 + 8, 22: 4 + 8, 24: 4}.items()] +
        [(("ResultRow", 25), (0, 4 + 8 + 1 + 4 + 8 + 5 + 8 + 10 + 6))])),
    # 10 rows; group_concat's result is ten names and nine separators
    "aggregates": (AGG, dict(
        [(("Column", at), (80 if at < 12 else 40, 0)) for at in (5, 7, 9, 11, 13, 16, 19)] +
        [(("AggStep", at), (80, 0)) for at in (6, 8, 10)] + [(("AggStep", at), (40, 0)) for at in (15, 18)] +
        [(("ResultRow", 31), (0, 4 * 8 + 58 + 40 + 4))])),
    # the index entry is (hello, 1), 8 bytes; the row's record 7, plus its rowid
    "unique": ("INSERT INTO q VALUES (?1)", {
        ("NoConflict", 10): (5, 0), ("IdxInsert", 13): (0, 8), ("Insert", 14): (0, 7 + 8)}),
    # three keys of two bytes, in records of four
    "sort": ("SELECT k FROM s ORDER BY k", {
        ("Column", 5): (6, 0), ("SorterInsert", 7): (0, 12), ("SorterData", 11): (12, 0), ("Column", 12): (6, 0),
        ("ResultRow", 13): (0, 6)}),
    # the schema's row is 45 bytes and a rowid; the entries (k, rowid) are 6, 6 and 5 bytes (rowid 1 takes none), and
    # SorterCompare is given the one before for the second and third
    "unique index": ("CREATE UNIQUE INDEX su ON s(k)", {
        ("Insert", 12): (0, 45 + 8), ("Column", 16): (6, 0), ("Rowid", 17): (24, 0), ("SorterInsert", 19): (0, 17),
        ("SorterCompare", 24): (12, 0), ("SorterData", 26): (17, 0), ("IdxInsert", 28): (0, 17)}),
    # the key of the index on x + 1 is made by nfcast's Add: (11, 1); the row's record is 4 bytes
    "expression": ("DELETE FROM e WHERE id = ?1", {
        ("SeekRowid", 5): (8, 0), ("Rowid", 6): (8, 0), ("Column", 8): (8, 0), ("Rowid", 10): (8, 0),
        ("IdxDelete", 11): (8 + 8, 0), ("Delete", 12): (0, 4 + 8)}),
    "delete": ("DELETE FROM t WHERE id = ?1", {
        ("SeekRowid", 5): (8, 0), ("Rowid", 6): (8, 0), ("Column", 8): (4, 0), ("Rowid", 9): (8, 0), ("IdxDelete", 10): (4 + 8, 0),
        ("Delete", 11): (0, 10 + 8)}),
    # three rows of d, records of 6 bytes. The trigger's sub-program, per row: upper reads old.k and log gets a record of 6 bytes
    "trigger": ("DELETE FROM d", {
        ("Rowid", 5): (24, 0), ("NotExists", 10): (24, 0), ("Column", 12): (12, 0), ("Delete", 13): (0, 3 * (6 + 8)),
        ("Program", 14): (12, 3 * (6 + 8))}),
}


def host(path):
    got = {}
    for fl, _, at, _, load, store in read(path):
        assert fl == "guest", fl
        got[at] = load, store
    got = {at: t for at, t in got.items() if t != (0, 0)}
    assert got == HOST, {at: (got.get(at), HOST.get(at)) for at in got.keys() | HOST.keys() if got.get(at) != HOST.get(at)}


def sql(path, output):
    listings, sub_steps, label = {}, {}, None
    for line in open(output):
        f = line.split()
        if line.startswith("== "):
            label, steps = line[3:].rsplit(None, 1)
            listings[label], sub_steps[label] = {}, int(steps)
        elif f and f[0].isdigit():
            listings[label][int(f[0])] = f[1]
    assert list(listings) == list(SQL), list(listings)
    got, programs = {}, 0
    for fl, fn, at, n, load, store in read(path):
        if fl != "sql":
            continue
        op, text = fn.split(" ", 1)
        if text == "PRAGMA integrity_check":
            continue
        # a long statement is cut at 80 bytes, with a hash
        names = [k for k, (s, _) in SQL.items() if text == s or (len(s) > 80 and text.startswith(s[:80] + "~"))]
        assert len(names) == 1, text
        assert listings[names[0]][at - 1] == op, (names[0], at, op)
        if op == "Program":
            programs += 1
            assert names[0] == "trigger" and n == 3 + sub_steps["trigger"], (n, sub_steps["trigger"])
        if (load, store) != (0, 0):
            got.setdefault(names[0], {})[op, at] = load, store
    assert programs == 1, programs
    for name, (_, want) in SQL.items():
        mine = got.get(name, {})
        assert mine == want, (name, {k: (mine.get(k), want.get(k)) for k in mine.keys() | want.keys() if mine.get(k) != want.get(k)})


if __name__ == "__main__":
    {"host": host, "sql": sql}[sys.argv[1]](*sys.argv[2:])
