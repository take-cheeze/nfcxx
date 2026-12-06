<?php
// Truthiness, &&, ||, and, or, xor, !, ??, ??=, ?:, isset, empty, casts.
$vals = [0, 1, -1, 0.0, 0.5, "", "0", "0.0", "a", [], [0], null, true, false];
foreach ($vals as $v) echo $v ? "T" : "F";
echo "\n";
function side($x) { echo "[$x]"; return $x; }
var_dump(side(0) && side(1), side(1) || side(2), side(1) and side(0), side(0) or side(3), true xor true, false xor true);
$r = false or true; var_dump($r);
$r2 = (false or true); var_dump($r2);
$u = ["a" => 1, "n" => null];
var_dump($u["a"] ?? "d", $u["n"] ?? "d", $u["zz"] ?? "d", $undef ?? "d", $u["a"]["deep"] ?? "d2");
$c = null; $c ??= "set"; $c ??= "again"; var_dump($c);
$arr2 = []; $arr2["k"] ??= 5; $arr2["k"] ??= 6; var_dump($arr2);
var_dump(0 ?: "zero", 5 ?: "five", isset($u["a"]), isset($u["n"]), isset($u["a"], $u["zz"]), isset($nope));
var_dump(empty($u["n"]), empty($u["a"]), empty($nothing), empty("0"), !empty([1]));
var_dump((int)"12abc", (int)3.99, (int)-3.99, (int)"1e3", (float)"1.5x", (string)1.0, (bool)"0", (bool)"0.0", (array)"s", (array)null);
var_dump(intval("  42  "), floatval("3.14"), strval(5), boolval([]), (int)true, (string)false);
var_dump(is_int(5), is_float(5.0), is_string(""), is_bool(false), is_array([]), is_null(null), is_numeric("1e5"), is_numeric("abc"), is_numeric(" 5"));
var_dump(gettype(1), gettype(1.5), gettype("s"), gettype(true), gettype([]), gettype(null));
$i = 5; $j = $i++ + ++$i; var_dump($i, $j);
$k = 1; $k = $k + $k++; var_dump($k);
print "printed\n";
$p = print ""; var_dump($p);
