# The ledger example in Ruby (tests/poly/sql.cpp runs it in every language; the output must equal ledger.out).
db = SqlDb.new(":memory:")
db.exec("CREATE TABLE acct(id INTEGER PRIMARY KEY, owner TEXT, bal INT);" \
        "CREATE TABLE audit(what TEXT, v);" \
        "CREATE TRIGGER moved AFTER UPDATE OF bal ON acct BEGIN INSERT INTO audit VALUES ('bal ' || old.owner, new.bal - old.bal); END")
ins = db.prepare("INSERT INTO acct(owner, bal) VALUES (?, ?)")
[["ann", 100], ["bob", 50], ["cy", 0]].each { |name, bal| ins.run([name, bal]) }
say("inserted", ins.runs)

# an SQL function written in Ruby, called by the machine
db.func("fee", 1, ->(x) { x * 2 + 1 })
say("charged", db.rows("UPDATE acct SET bal = fee(bal) WHERE bal > ? RETURNING owner, bal", [10]))
say("audit", db.rows("SELECT what, v FROM audit ORDER BY rowid"))

q = db.prepare("SELECT owner, bal, bal * 1.5, length(x'00ff') FROM acct WHERE bal >= ? ORDER BY id")
say("rich", q.run([100]))
say("rich again", q.run([150]))
say("on nfcast", q.native > 0 && q.runs == 2)
say("fee calls", db.prepare("SELECT sum(fee(bal)) FROM acct").run([]))
say("null is nil", db.rows("SELECT NULL, 1")[0][0].nil?)

say("error", (begin; db.rows("SELECT * FROM nope"); nil; rescue => e; e.message; end).include?("no such table: nope"))
db.close
say("closed", (begin; db.rows("SELECT 1"); nil; rescue => e; e.message; end).include?("the database is closed"))
