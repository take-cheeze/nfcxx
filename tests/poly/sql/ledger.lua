-- The ledger example in Lua, run by Lua 5.4 and by nfcast (tests/poly/sql.cpp; the output must equal ledger.out).
local db = SqlDb.new(":memory:")
db:exec("CREATE TABLE acct(id INTEGER PRIMARY KEY, owner TEXT, bal INT);" ..
        "CREATE TABLE audit(what TEXT, v);" ..
        "CREATE TRIGGER moved AFTER UPDATE OF bal ON acct BEGIN INSERT INTO audit VALUES ('bal ' || old.owner, new.bal - old.bal); END")
local ins = db:prepare("INSERT INTO acct(owner, bal) VALUES (?, ?)")
for _, r in ipairs({{"ann", 100}, {"bob", 50}, {"cy", 0}}) do ins:run({r[1], r[2]}) end
say("inserted", ins.runs)

-- an SQL function written in Lua, called by the machine
db:func("fee", 1, function(x) return x * 2 + 1 end)
say("charged", db:rows("UPDATE acct SET bal = fee(bal) WHERE bal > ? RETURNING owner, bal", {10}))
say("audit", db:rows("SELECT what, v FROM audit ORDER BY rowid"))

local q = db:prepare("SELECT owner, bal, bal * 1.5, length(x'00ff') FROM acct WHERE bal >= ? ORDER BY id")
say("rich", q:run({100}))
say("rich again", q:run({150}))
say("on nfcast", q.native > 0 and q.runs == 2)
say("fee calls", db:prepare("SELECT sum(fee(bal)) FROM acct"):run({}))
say("null is nil", db:rows("SELECT NULL, 1")[1][1] == nil)

local function errmsg(f)
  local ok, e = pcall(f)
  if ok then return "" end
  return type(e) == "table" and e.message or tostring(e)
end
say("error", errmsg(function() return db:rows("SELECT * FROM nope") end):find("no such table: nope", 1, true) ~= nil)
db:close()
say("closed", errmsg(function() return db:rows("SELECT 1") end):find("the database is closed", 1, true) ~= nil)
