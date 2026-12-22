-- Known counts per instruction of the SQL machine (tests/ast/counts/lines.py, docs/notes/ast.md, "Counts per line"): the SELECT and
-- the two INSERTs, the second of which runs a trigger's sub-program.
local n = 100
local db = sql.open(":memory:")
db:exec("CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, x INTEGER)")
db:exec("CREATE TABLE u(name TEXT)")
db:exec("CREATE TABLE v(c INTEGER); INSERT INTO v VALUES (0)")
db:exec("CREATE TRIGGER tr AFTER INSERT ON u BEGIN UPDATE v SET c = c + 1; END")
local add = db:prepare("INSERT INTO t(name, x) VALUES (?1, ?2)")
for i = 1, n do add("aaaaaaaaaa", i) end
local q = db:prepare("SELECT id, name, x + 1 FROM t WHERE x > ?1")
local rows = q(n // 2)
local copy = db:prepare("INSERT INTO u SELECT name FROM t")
copy()
-- every instruction dispatched, and those of the sub-programs, per statement: the lines of each add up to it
for _, s in ipairs({add, q, copy}) do
  local st = sql.stats(s)
  print(st.native + st.generic + st.sub_steps, st.sub_steps)
  print(sql.listing(s))
end
local b = sql.blob("abc")
local bytes = b.bytes
