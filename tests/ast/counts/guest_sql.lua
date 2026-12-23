-- Known bytes of the SQL machine beyond columns and records (tests/ast/counts/guest.py, docs/notes/ast.md, "The SQL machine"): the
-- keys of seeks, built-in functions and aggregates, deletes, sorting and a trigger's sub-program. Each statement is prepared and run
-- once, and its program printed.
local db = sql.open(":memory:")
db:exec("CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, x INTEGER); CREATE INDEX ti ON t(name)")
db:exec("CREATE TABLE e(id INTEGER PRIMARY KEY, x INTEGER); CREATE INDEX ei ON e(x + 1)")
db:exec("CREATE TABLE q(k TEXT UNIQUE)")
db:exec("CREATE TABLE s(k TEXT)")
db:exec("CREATE TABLE log(a TEXT)")
db:exec("CREATE TABLE d(k TEXT)")
db:exec("CREATE TRIGGER dd AFTER DELETE ON d BEGIN INSERT INTO log VALUES (upper(old.k)); END")
for i = 1, 10 do db:exec("INSERT INTO t VALUES (" .. i .. ", 'abcd', 1000)") end
db:exec("INSERT INTO e VALUES (1, 10), (2, 20)")
db:exec("INSERT INTO s VALUES ('rs'), ('pq'), ('qr')")
db:exec("INSERT INTO d VALUES ('wxyz'), ('wxyz'), ('wxyz')")
local function run(label, text, ...)
  local q = db:prepare(text)
  q(...)
  local st = sql.stats(q)
  print("== " .. label, st.sub_steps)
  print(sql.listing(q))
end
run("rowid", "SELECT x FROM t WHERE id = ?1", 3)
run("index", "SELECT id FROM t WHERE name = ?1", "abcd")
run("functions", "SELECT upper(name), length(name), substr(name, 1, 1), lower(name), hex(name), replace(name, 'b', 'BB'), "
                 .. "concat(name, x), concat_ws('--', name, x), quote(name) FROM t WHERE id = ?1", 1)
run("aggregates", "SELECT sum(x), total(x), avg(x), count(x), group_concat(name, '--'), string_agg(name, ''), max(name) FROM t")
run("unique", "INSERT INTO q VALUES (?1)", "hello")
run("sort", "SELECT k FROM s ORDER BY k")
run("unique index", "CREATE UNIQUE INDEX su ON s(k)")
run("expression", "DELETE FROM e WHERE id = ?1", 1)
run("delete", "DELETE FROM t WHERE id = ?1", 3)
run("trigger", "DELETE FROM d")
print(db:rows("PRAGMA integrity_check")[1][1])
