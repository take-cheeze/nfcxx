-- The `sql` library: statements as functions run by the nfcast machine, SQL functions written in the script, blobs, errors.
local db = sql.open(":memory:")
db:exec("CREATE TABLE p(id INTEGER PRIMARY KEY, name TEXT, score REAL, data BLOB)")

local ins = db:prepare("INSERT INTO p(name, score, data) VALUES (?, ?, ?)")
for i = 1, 5 do ins("n" .. i, i * 1.5, sql.blob(string.rep("x", i))) end
print(sql.stats(ins).runs, sql.stats(ins).rows)

local q = db:prepare("SELECT id, name, score, length(data), data FROM p WHERE score > ? ORDER BY id DESC")
for _, row in ipairs(q(3)) do
  print(row[1], row[2], row[3], row[4], tostring(row[5]), row[5].len, row[5].bytes, row.n)
end
print(#q(100), #q(0))

-- NULL is nil; row.n counts the columns
local r = db:rows("SELECT 1, NULL, 3, NULL")[1]
print(r[1], r[2], r[3], r[4], r.n)

-- parameters: nil, booleans, numbers, strings, blobs
r = db:rows("SELECT ?1, ?2, ?3, ?4, ?5, typeof(?6), ?7 + 0", nil, true, false, 42, 2.5, sql.blob("\0\1"), "17")[1]
print(r[1], r[2], r[3], r[4], r[5], r[6], r[7], r.n)

-- an SQL function written here, called by the machine and by SQLite (a refused program falls back to sqlite3_step in rows)
db:func("shout", 1, function(s) return s:upper() .. "!" end)
local names = db:prepare("SELECT shout(name) FROM p WHERE id <= 2 ORDER BY id")
local rows = names()
print(rows[1][1], rows[2][1], sql.stats(names).script_calls)
db:func("pick", -1, function(...) return select("#", ...) end)
print(db:rows("SELECT pick(), pick(1), pick(1, 2, 3)")[1][3])

-- SQL inside an SQL function
db:func("cnt", 0, function() return db:rows("SELECT count(*) FROM p")[1][1] end)
print(db:rows("SELECT cnt(), cnt() + 1")[1][2])

-- errors: SQLite's messages
print(pcall(function() return db:rows("SELECT abs(-9223372036854775808)") end))
print(pcall(function() return db:prepare("SELECT nosuch FROM p") end))
print(pcall(function() return db:rows("SELECT ?", {}) end))
print(pcall(function() return db:rows("SELECT ?", 1, 2) end))
db:func("bad", 0, function() return {} end)
print(pcall(function() return db:rows("SELECT bad()") end))
db:func("fails", 1, function(x) error("no " .. x, 0) end)
print(pcall(function() return db:rows("SELECT fails('way')") end))
print(#db:rows("SELECT * FROM p"))

-- a statement that calls itself through a function is already running
local self_q
db:func("again", 0, function() return #self_q() end)
self_q = db:prepare("SELECT again()")
print(pcall(self_q))
print(#q(0))

-- a trigger: its sub-program runs with SQLite's code inside the machine's run
db:exec("CREATE TABLE l(x); CREATE TRIGGER tr AFTER INSERT ON p BEGIN INSERT INTO l VALUES (new.id * 10); END")
local trig = db:prepare("INSERT INTO p(name) VALUES ('t') RETURNING id")
print(trig()[1][1], db:rows("SELECT x FROM l")[1][1], sql.stats(trig).sub_steps > 0)
-- an EXPLAIN is refused by the machine; rows falls back to SQLite
print(pcall(function() return db:prepare("EXPLAIN SELECT 1") end))
print(#db:rows("EXPLAIN SELECT 1") > 0)

-- the schema changes under a prepared statement: it is prepared again
local all = db:prepare("SELECT * FROM p WHERE id = 1")
print(all()[1].n)
db:exec("ALTER TABLE p ADD COLUMN extra DEFAULT 'more'")
print(all()[1].n, all()[1][5], sql.stats(all).reprepares)

-- the listing says who runs each instruction
local listing = sql.listing(db:prepare("SELECT id + 1 FROM p"))
print(listing:find("Add", 1, true) ~= nil, listing:find("nfcast", 1, true) ~= nil, listing:find("sqlite", 1, true) ~= nil)
db:close()
print(pcall(function() return db:rows("SELECT 1") end))
