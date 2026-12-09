# The ledger example in Python (tests/poly/sql.cpp runs it in every language; the output must equal ledger.out).
db = SqlDb(":memory:")
db.exec("CREATE TABLE acct(id INTEGER PRIMARY KEY, owner TEXT, bal INT);"
        "CREATE TABLE audit(what TEXT, v);"
        "CREATE TRIGGER moved AFTER UPDATE OF bal ON acct BEGIN INSERT INTO audit VALUES ('bal ' || old.owner, new.bal - old.bal); END")
ins = db.prepare("INSERT INTO acct(owner, bal) VALUES (?, ?)")
for name, bal in [("ann", 100), ("bob", 50), ("cy", 0)]:
    ins.run([name, bal])
say("inserted", ins.runs)

# an SQL function written in Python, called by the machine
db.func("fee", 1, lambda x: x * 2 + 1)
say("charged", db.rows("UPDATE acct SET bal = fee(bal) WHERE bal > ? RETURNING owner, bal", [10]))
say("audit", db.rows("SELECT what, v FROM audit ORDER BY rowid"))

q = db.prepare("SELECT owner, bal, bal * 1.5, length(x'00ff') FROM acct WHERE bal >= ? ORDER BY id")
say("rich", q.run([100]))
say("rich again", q.run([150]))
say("on nfcast", q.native > 0 and q.runs == 2)
say("fee calls", db.prepare("SELECT sum(fee(bal)) FROM acct").run([]))
say("null is nil", db.rows("SELECT NULL, 1")[0][0] is None)

def errmsg(f):
    try:
        f()
    except Exception as e:
        return str(e)
    return ""

say("error", "no such table: nope" in errmsg(lambda: db.rows("SELECT * FROM nope")))
db.close()
say("closed", "the database is closed" in errmsg(lambda: db.rows("SELECT 1")))
