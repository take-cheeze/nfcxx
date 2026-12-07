<?php
$p = new PDO("sqlite::memory:");
$p->sqliteCreateAggregate("ag", function ($c, $n, ...$v) {
    echo "step ", var_export($c, true), " $n ", json_encode($v), "\n";
    return ($c ?? 0) + $v[0];
}, function ($c, $n) {
    echo "fin ", var_export($c, true), " $n\n";
    return $c;
});
$p->exec("create table t(x)");
$p->exec("insert into t values (1),(2),(3)");
var_dump($p->query("select ag(x) from t")->fetchColumn());
var_dump($p->query("select ag(x) from t where 0")->fetchColumn());
$p->sqliteCreateCollation("rev", fn($a, $b) => strcmp($b, $a));
$p->exec("create table s(x)");
$p->exec("insert into s values ('a'),('c'),('b')");
var_dump($p->query("select x from s order by x collate rev")->fetchAll(PDO::FETCH_COLUMN));
$p->sqliteCreateFunction("rb", fn($b) => $b ? true : false);
var_dump($p->query("SELECT rb(1), rb(0), typeof(rb(1)), typeof(rb(0))")->fetch(PDO::FETCH_NUM));
$p->sqliteCreateFunction("ty", fn(...$a) => implode(",", array_map("gettype", $a)));
var_dump($p->query("SELECT ty(1, 1.5, 's', NULL, X'00'), ty()")->fetch(PDO::FETCH_NUM));
$p->sqliteCreateFunction("dbl", fn($x) => $x * 2, 1, PDO::SQLITE_DETERMINISTIC);
var_dump($p->query("SELECT dbl(21), dbl(1.25), typeof(dbl(2)), dbl(NULL)")->fetch(PDO::FETCH_NUM));
$p->sqliteCreateFunction("boom", function ($x) { throw new RuntimeException("boom $x"); });
$p->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
try {
    $p->query("SELECT boom(7)");
} catch (Throwable $e) {
    echo get_class($e), ": ", $e->getMessage(), "\n";
}
try {
    $p->exec("SELECT boom(8)");
} catch (Throwable $e) {
    echo get_class($e), ": ", $e->getMessage(), "\n";
}
var_dump($p->query("SELECT dbl(5)")->fetchColumn());
var_dump($p->query("SELECT x FROM t WHERE dbl(x) > 3 ORDER BY x")->fetchAll(PDO::FETCH_COLUMN));
