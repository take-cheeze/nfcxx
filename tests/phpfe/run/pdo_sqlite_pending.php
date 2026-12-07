<?php
// Statements dropped in the middle of their rows: php frees them; the runtime reads their rest when SQLite needs them
// out of the way (a COMMIT, a DROP TABLE), and a statement still held gets the rows it had not fetched.
$p = new PDO("sqlite::memory:");
$p->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
$p->exec("create table t(x)");
$p->exec("insert into t values (1),(2),(3)");
function first(PDO $p, string $sql) { return $p->query($sql)->fetchColumn(); }
$p->beginTransaction();
var_dump(first($p, "PRAGMA journal_mode"));
var_dump(first($p, "select x from t"));
$p->exec("insert into t values (4)");
var_dump($p->commit());
var_dump(first($p, "select count(*) from t"));
$p->beginTransaction();
var_dump(first($p, "PRAGMA foreign_keys = ON"));
$st = $p->prepare("insert into t values (?)");
$st->execute([5]);
var_dump($p->commit());
$p->exec("create table u(y)");
var_dump(first($p, "select x from t order by x"));
$p->exec("drop table u");
echo "dropped\n";
var_dump($p->query("select group_concat(x) from t")->fetchColumn());
