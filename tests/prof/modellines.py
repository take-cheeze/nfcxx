"""The rows tools/prof/model.c makes from ir_lines (tests/prof/model.sh), on a database written by hand.

  modellines.py MODEL DB
"""
import os
import sqlite3
import subprocess
import sys


def model(exe, path, run):
    out = subprocess.run([exe, path, str(run)], check=True, capture_output=True, text=True).stdout
    return out, {f[0]: f[1:] for f in (line.split() for line in out.splitlines()) if len(f) in (7, 8)}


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
-- a record with the measured peak and caches: 8 G instr/s; L1 100, L2 20, DRAM 4 GB/s
INSERT INTO runs VALUES (4, 'clock         : 2.000 GHz (dependent add chain)
peak instr    : 8.00 G instr/s (independent adds and loads)
L1 bandwidth  : 100.00 GB/s (32-byte loads; 50.00 with 8-byte)
L2 bandwidth  : 20.00 GB/s (32-byte loads; 10.00 with 8-byte)
mem bandwidth : 4.00 GB/s (streaming read)');
INSERT INTO runs VALUES (5, (SELECT machine FROM runs WHERE run_id = 4));
INSERT INTO sites VALUES (4, 1, 'far', NULL, 0, 4000);
INSERT INTO sites VALUES (4, 2, 'mid', NULL, 0, 200);
INSERT INTO sites VALUES (4, 3, 'near', NULL, 0, 25);
-- intensities 4, 1, 0.2, 0.05: the roofs meet at 2 (DRAM), 0.4 (L2) and 0.08 (L1)
INSERT INTO ir_lines VALUES (4, 'p', 'a.c', 'cpu', 1, 4000, 500, 500, 0, 0, 0);
INSERT INTO ir_lines VALUES (4, 'p', 'a.c', 'far', 2, 1000, 500, 500, 0, 0, 0);
INSERT INTO ir_lines VALUES (4, 'p', 'a.c', 'mid', 3, 200, 500, 500, 0, 0, 0);
INSERT INTO ir_lines VALUES (4, 'p', 'a.c', 'near', 4, 50, 500, 500, 0, 0, 0);
INSERT INTO sites VALUES (5, 1, 'proxy', 400, 100, 100);
-- the record of run 4 with an L3 of 10 GB/s: the roofs meet at 0.8 instructions a byte
INSERT INTO runs VALUES (6, (SELECT replace(machine, 'mem bandwidth', 'L3 bandwidth  : 10.00 GB/s (32-byte loads; 5.00 with 8-byte)
mem bandwidth') FROM runs WHERE run_id = 4));
-- half: intensity 0.6, under the L3's balance; l3: 5 G instr/s, past DRAM's 4 and under L3's 8
INSERT INTO sites VALUES (6, 1, 'half', NULL, 0, 1000);
INSERT INTO sites VALUES (6, 2, 'l3', NULL, 0, 200);
INSERT INTO ir_lines VALUES (6, 'p', 'a.c', 'half', 1, 600, 500, 500, 0, 0, 0);
INSERT INTO ir_lines VALUES (6, 'p', 'a.c', 'l3', 2, 1000, 500, 500, 0, 0, 0);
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
    assert "clock x 1 IPC" in out, out
    out, rows = model(exe, path, 4)
    assert "8.00 G instr/s (measured); GB/s: L1 100.00, L2 20.00, DRAM 4.00" in out, out
    # function: work, traffic, intensity, attainable (L1's ceiling), eff, bound, data
    assert rows["cpu"] == ["4000", "1000", "4.0000", "8.00", "n/a", "compute", "n/a"], out
    assert rows["far"] == ["1000", "1000", "1.0000", "8.00", "3.1%", "mem-if-DRAM", "DRAM"], out
    assert rows["mid"] == ["200", "1000", "0.2000", "8.00", "12.5%", "mem-if-L2", "L2"], out
    assert rows["near"] == ["50", "1000", "0.0500", "5.00", "40.0%", "memory", "L1"], out
    assert "L3" not in out, out  # a record without the line keeps the three roofs
    out, rows = model(exe, path, 6)
    assert "GB/s: L1 100.00, L2 20.00, L3 10.00, DRAM 4.00" in out, out
    assert rows["half"] == ["600", "1000", "0.6000", "8.00", "7.5%", "mem-if-L3", "DRAM"], out
    assert rows["l3"] == ["1000", "1000", "1.0000", "8.00", "62.5%", "mem-if-DRAM", "L3"], out
    out, rows = model(exe, path, 5)
    assert "PROXY" in out and "peak 8.00 G instr/s (measured), DRAM bandwidth 4.00" in out, out
    assert rows["proxy"] == ["400", "100", "4.0000", "8.00", "50.0%", "compute"], out
    out, rows = model(exe, path, 2)
    assert "no clock or bandwidth" in out and rows["dense"] == ["10", "8", "1.2500", "n/a", "n/a", "n/a"], out
    out, rows = model(exe, path, 3)
    assert "--profile-ir" not in out and "no clock or bandwidth" in out, out
    print("  model on ir_lines: ok")


main()
