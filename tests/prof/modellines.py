"""The rows tools/prof/model.c makes from ir_lines (tests/prof/model.sh), on a database written by hand.

  modellines.py MODEL DB
"""
import os
import sqlite3
import subprocess
import sys


def model(exe, path, run):
    out = subprocess.run([exe, path, str(run)], check=True, capture_output=True, text=True).stdout
    return out, {f[0]: f[1:] for f in (line.split() for line in out.splitlines()) if len(f) == 7}


def main():
    exe, path = sys.argv[1], sys.argv[2]
    if os.path.exists(path):
        os.remove(path)
    db = sqlite3.connect(path)
    db.executescript("""
CREATE TABLE runs(run_id INTEGER PRIMARY KEY, machine TEXT);
CREATE TABLE sites(run_id INTEGER, site INTEGER, name TEXT, self_instructions INTEGER, alloc_bytes INTEGER,
  exclusive_ns INTEGER);
CREATE TABLE ir_lines(run_id INTEGER, object TEXT, file TEXT, function TEXT, line INTEGER, instructions INTEGER,
  load_bytes INTEGER, store_bytes INTEGER, stack_load_bytes INTEGER, stack_store_bytes INTEGER, unsized INTEGER);
-- 2 G instr/s and 4 GB/s: the roofs meet at 0.5 instructions a byte
INSERT INTO runs VALUES (1, 'clock         : 2.000 GHz
mem bandwidth : 4.00 GB/s');
INSERT INTO runs VALUES (2, NULL);
INSERT INTO runs VALUES (3, NULL);
INSERT INTO sites VALUES (1, 1, 'dense', NULL, 0, 1000);
INSERT INTO sites VALUES (1, 2, 'stream', NULL, 0, 100);
INSERT INTO sites VALUES (1, 3, 'twice', NULL, 0, 100);
-- two lines of one function add up; the stack's bytes are not traffic
INSERT INTO ir_lines VALUES (1, 'p', 'a.c', 'dense', 1, 600, 40, 10, 9999, 9999, 0);
INSERT INTO ir_lines VALUES (1, 'p', 'a.c', 'dense', 2, 400, 30, 20, 0, 0, 0);
INSERT INTO ir_lines VALUES (1, 'p', 'a.c', 'stream', 3, 100, 600, 400, 0, 0, 2);
INSERT INTO ir_lines VALUES (1, 'p', 'a.c', 'twice', 4, 8, 0, 0, 0, 0, 0);
INSERT INTO ir_lines VALUES (1, 'q.so', 'b.c', 'twice', 4, 8, 0, 0, 0, 0, 0);
INSERT INTO ir_lines VALUES (2, 'p', 'a.c', 'dense', 1, 10, 4, 4, 0, 0, 0);
-- a file without the byte events: the sites are the rows
INSERT INTO ir_lines VALUES (3, 'p', 'a.c', 'dense', 1, 10, NULL, NULL, NULL, NULL, NULL);
""")
    db.commit()
    out, rows = model(exe, path, 1)
    # function: work, traffic, intensity, attainable, eff, bound
    assert rows["dense"] == ["1000", "100", "10.0000", "2.00", "50.0%", "compute"], out
    assert rows["stream"] == ["100", "1000", "0.1000", "0.40", "250.0%", "memory"], out
    # two functions of one name: no time to give either
    assert out.count("twice") == 2 and rows["twice"] == ["8", "0", "inf", "2.00", "n/a", "compute"], out
    assert "2 accesses of unknown size" in out, out
    assert out.index("stream") < out.index("dense"), out  # by traffic
    out, rows = model(exe, path, 2)
    assert "no clock or bandwidth" in out and rows["dense"] == ["10", "8", "1.2500", "n/a", "n/a", "n/a"], out
    out, rows = model(exe, path, 3)
    assert "--profile-ir" not in out and "no clock or bandwidth" in out, out
    print("  model on ir_lines: ok")


main()
