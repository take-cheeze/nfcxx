// The ledger example in Go (yaegi; tests/poly/sql.cpp runs it in every language; the output must equal ledger.out).
db := NewSqlDb(":memory:")
db.Exec("CREATE TABLE acct(id INTEGER PRIMARY KEY, owner TEXT, bal INT);" +
	"CREATE TABLE audit(what TEXT, v);" +
	"CREATE TRIGGER moved AFTER UPDATE OF bal ON acct BEGIN INSERT INTO audit VALUES ('bal ' || old.owner, new.bal - old.bal); END")
ins := db.Prepare("INSERT INTO acct(owner, bal) VALUES (?, ?)")
for _, r := range [][]any{{"ann", 100}, {"bob", 50}, {"cy", 0}} {
	ins.Run(r)
}
say("inserted", ins.Runs())

// an SQL function written in Go, called by the machine
db.Func("fee", 1, func(x int) int { return x*2 + 1 })
say("charged", db.Rows("UPDATE acct SET bal = fee(bal) WHERE bal > ? RETURNING owner, bal", []any{10}))
say("audit", db.Rows("SELECT what, v FROM audit ORDER BY rowid"))

q := db.Prepare("SELECT owner, bal, bal * 1.5, length(x'00ff') FROM acct WHERE bal >= ? ORDER BY id")
say("rich", q.Run([]any{100}))
say("rich again", q.Run([]any{150}))
say("on nfcast", q.Native() > 0 && q.Runs() == 2)
say("fee calls", db.Prepare("SELECT sum(fee(bal)) FROM acct").Run([]any{}))
say("null is nil", db.Rows("SELECT NULL, 1").([]any)[0].([]any)[0] == nil)

func errmsg(f func()) (out string) {
	defer func() {
		if r := recover(); r != nil {
			out = nfc.ErrMessage(r)
		}
	}()
	f()
	return ""
}
say("error", strings.Contains(errmsg(func() { db.Rows("SELECT * FROM nope") }), "no such table: nope"))
db.Close()
say("closed", strings.Contains(errmsg(func() { db.Rows("SELECT 1") }), "the database is closed"))
