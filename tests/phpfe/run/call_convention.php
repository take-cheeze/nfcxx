<?php
// Direct calls hand their arguments over: an untyped or array parameter takes the argument's value, which must still
// be a copy (the caller's variable keeps its own array), and func_get_args() reads the arguments as passed.
function mutate_copy($arr) { $arr[] = 99; return count($arr); }
function keep($arr) { return $arr; }
function args_of() { return func_get_args(); }
function opt($a, $b = [7]) { $b[] = $a; return $b; }
function varg($first, ...$rest) { return [$first, count($rest), $rest[0] ?? null]; }
function byref(&$x, $y) { $x .= $y; return $x; }
function nest($s) { return strtoupper(keep($s)) . keep(strrev($s)); }

$a = [1, 2];
echo mutate_copy($a), " ", count($a), "\n";
$b = keep($a); $b[] = 5; echo count($a), " ", count($b), "\n";
echo json_encode(args_of(1, [2], "x")), "\n";
echo json_encode(opt(3)), json_encode(opt(4, [1])), "\n";
echo json_encode(varg(1, 2, 3)), json_encode(varg(9)), "\n";
$s = "ab"; echo byref($s, "cd"), " ", $s, "\n";
echo nest("abc"), "\n";
$u = null; echo json_encode(keep($u)), "\n";
for ($i = 0; $i < 3; $i++) { $t = keep([$i, $i]); $t[0] = -1; echo $t[0], $t[1], " "; }
echo "\n";
