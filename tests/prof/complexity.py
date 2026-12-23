"""Checks tools/prof/complexity.c (tests/prof/complexity.sh).

  complexity.py TOOL HAND_DB                the verdicts on a database written by hand
  complexity.py TOOL DB SRC                 and on the runs of tests/prof/scaling.c
"""
import math
import os
import re
import sqlite3
import subprocess
import sys

SIZES = [1000, 2000, 4000, 8000, 16000, 32000]


def run(tool, db, *args):
    return subprocess.run([tool, db, *args], capture_output=True, text=True)


def rows(out, title):
    """key -> (verdict 1, exp, value, verdict 2, exp, value) of the table headed TITLE"""
    found, inside = {}, False
    g = r"(?:n log n|log n|n\^2|n\^3|n|1)"  # one model; a verdict is one, two joined by "|", "none" or "-"
    cell = r"\s+(none|-|" + g + r"(?:\|" + g + r")?)\s+(-|-?\d+\.\d+)\s+(\d+)"
    for line in out.splitlines():
        if not line:
            inside = False
        elif re.match(re.escape(title) + r"\s+(instructions|time)", line):
            inside = True
        elif inside:
            m = re.match(r"(.*?)" + cell + cell + r"\s*$", line)
            if m:
                found[m.group(1).strip()] = m.groups()[1:]
    return found


def by_hand(tool, path):
    if os.path.exists(path):
        os.remove(path)
    db = sqlite3.connect(path)
    db.executescript("""
CREATE TABLE runs(run_id INTEGER PRIMARY KEY, input_size REAL);
CREATE TABLE ir_lines(run_id INTEGER, object TEXT, file TEXT, function TEXT, line INTEGER, instructions INTEGER,
  load_bytes INTEGER, store_bytes INTEGER);
CREATE TABLE sites(run_id INTEGER, name TEXT, exclusive_ns INTEGER, alloc_bytes INTEGER);
""")
    shapes = {  # line: (instructions, bytes), and the verdicts expected
        1: (lambda n: 500, lambda n: 0, "1", "-"),
        2: (lambda n: 100 + 30 * math.log2(n), lambda n: 7 * n + 9000, "log n", "n"),
        3: (lambda n: 12 * n * math.log2(n) + 400, lambda n: 3 * n * n + 20 * n, "n log n", "n^2"),
        4: (lambda n: n ** 3 / 100, lambda n: 2 ** (n / 1000), "n^3", "none"),
    }
    for run_id, n in enumerate(SIZES, 1):
        db.execute("INSERT INTO runs VALUES (?, ?)", (run_id, n))
        for line, (instr, nbytes, _, _) in shapes.items():
            db.execute("INSERT INTO ir_lines VALUES (?, 'p', 'h.c', 'f', ?, ?, ?, 0)",
                       (run_id, line, round(instr(n)), round(nbytes(n))))
        # a time that is linear but for 3%, up and down
        db.execute("INSERT INTO sites VALUES (?, 'noisy', ?, ?)", (run_id, round(50 * n * (1.03 if run_id % 2 else 0.97)), 16 * n))
    db.commit()
    p = run(tool, path)
    assert p.returncode == 0, p.stderr
    got = rows(p.stdout, "line")
    for line, (_, _, instr, nbytes) in shapes.items():
        row = got["h.c:%d f" % line]
        assert (row[0], row[3]) == (instr, nbytes), (line, row, p.stdout)
    site = rows(p.stdout, "site")["noisy"]
    assert site[0].startswith("n") and "n^2" not in site[0] and site[3] == "n", (site, p.stdout)
    assert "one run at some sizes" in p.stdout, p.stdout
    # repeated sizes: a time takes the least run, so a run slowed at every other size does not count; bytes are averaged
    for run_id, n in enumerate(SIZES, 1):
        again = len(SIZES) + run_id
        db.execute("INSERT INTO runs VALUES (?, ?)", (again, n))
        db.execute("INSERT INTO sites VALUES (?, 'slowed', ?, ?)", (run_id, 40 * n, 16 * n))
        db.execute("INSERT INTO sites VALUES (?, 'slowed', ?, ?)", (again, 40 * n * (3 if run_id % 2 else 1), 48 * n))
        db.execute("INSERT INTO sites VALUES (?, 'noisy', ?, ?)", (again, 80 * n, 16 * n))
    db.commit()
    p = run(tool, path)
    assert p.returncode == 0 and "one run at some sizes" not in p.stdout, p.stdout
    site = rows(p.stdout, "site")["slowed"]
    assert (site[0], site[2], site[3], site[5]) == ("n", str(40 * SIZES[-1]), "n", str(32 * SIZES[-1])), (site, p.stdout)
    db.execute("DELETE FROM runs WHERE run_id > ?", (len(SIZES),))
    db.execute("DELETE FROM sites WHERE run_id > ? OR name = 'slowed'", (len(SIZES),))
    db.commit()
    # what nfcast ran as native code is in columns of its own (not in a database of an older layout, as above)
    assert "interpreter's part only" not in p.stdout, p.stdout
    db.execute("ALTER TABLE ir_lines ADD COLUMN tier_passes INTEGER")
    for run_id, n in enumerate(SIZES, 1):
        db.execute("UPDATE ir_lines SET tier_passes = ? WHERE run_id = ? AND line = 1", (n * n, run_id))
    db.commit()
    p = run(tool, path)
    assert "C tier" in p.stdout and "JIT" not in p.stdout and p.stdout.count("interpreter's part only") == 1, p.stdout
    title = "line, in compiled code (loop iterations, function entries)"
    (row,) = [line for line in p.stdout.split(title)[1].splitlines()[1:2]]
    assert re.match(r"h\.c:1 f\s+n\^2\s+2\.00\s+%d\s" % SIZES[-1] ** 2, row), p.stdout
    # too few sizes, and runs without a size, are refused
    p = run(tool, path, "1", "2", "3")
    assert p.returncode == 1 and "3 sizes, at least 4" in p.stdout, (p.stdout, p.stderr)
    p = run(tool, path, "1", "2", "3", "4")
    assert p.returncode == 0 and "from 1000 to 8000" in p.stdout, p.stdout
    db.execute("UPDATE runs SET input_size = NULL")
    db.commit()
    assert run(tool, path).returncode == 1
    print("  complexity on a database written by hand: ok")


def real(tool, path, src):
    p = run(tool, path, "--top", "100")
    assert p.returncode == 0, p.stderr
    print(p.stdout)
    text = open(src).read().splitlines()

    def verdicts(mark):
        (ln,) = [i + 1 for i, t in enumerate(text) if t.endswith("/* %s */" % mark)]
        row = [v for k, v in rows(p.stdout, "line").items() if k.endswith("scaling.c:%d main" % ln)]
        assert len(row) == 1, (mark, ln, p.stdout)
        return row[0][0], row[0][3]

    assert verdicts("SUM") == ("n", "n"), verdicts("SUM")
    # libc's memmove counts no instructions; its bytes are counted
    assert verdicts("MEMMOVE") == ("n", "n^2"), verdicts("MEMMOVE")
    assert verdicts("INSERTION") == ("n^2", "n^2"), verdicts("INSERTION")
    assert verdicts("MERGE") == ("n log n", "n log n"), verdicts("MERGE")
    assert rows(p.stdout, "")["whole program"][0] == "n^2"
    print("  complexity on tests/prof/scaling.c: ok")


if len(sys.argv) == 3:
    by_hand(sys.argv[1], sys.argv[2])
else:
    real(sys.argv[1], sys.argv[2], sys.argv[3])
