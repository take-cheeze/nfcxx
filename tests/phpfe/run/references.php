<?php
// References: =&, by-reference parameters, foreach by reference, references in arrays; global and static variables.
$a = 1;
$b = &$a;
$b = 2;
echo "a=$a b=$b\n";
unset($b);
$b = 3;
echo "a=$a b=$b\n";

function inc(&$x, $by = 1) { $x += $by; }
$n = 5;
inc($n);
inc($n, 10);
echo "n=$n\n";
$arr = [1, 2, 3];
inc($arr[1], 100);
print_r($arr);
$m = ['k' => ['x' => 1]];
inc($m['k']['x']);
inc($m['k']['new']);
print_r($m);

function swap(&$p, &$q) { [$p, $q] = [$q, $p]; }
$s = "left"; $t = "right";
swap($s, $t);
echo "$s $t\n";

$list = [1, 2, 3, 4];
foreach ($list as &$v) $v *= 2;
unset($v);
print_r($list);
foreach ($list as $k => &$v) {
    if ($k == 0) $list[] = 99;  // the loop sees the element added
    $v = $v + 1;
}
unset($v);
print_r($list);

$x = 1;
$refs = [&$x, &$x];
$refs[0] = 7;
echo "x=$x\n";
var_dump($refs);

$data = ['a' => 1, 'b' => 2];
$ref = &$data['a'];
$copy = $data;     // the element stays shared with $ref in both arrays
$ref = 100;
echo $data['a'], " ", $copy['a'], "\n";
unset($ref);


$counter = 0;
function bump() {
    global $counter;
    $counter++;
}
bump(); bump();
echo "counter=$counter\n";

function setGlobal() {
    global $newGlobal;
    $newGlobal = "made inside";
}
setGlobal();
echo $newGlobal, "\n";

function ids() {
    static $next = 1, $seen = [];
    $seen[] = $next;
    return $next++;
}
ids(); ids();
echo ids(), "\n";

function fib($n) {
    static $memo = [];
    if ($n < 2) return $n;
    if (isset($memo[$n])) return $memo[$n];
    return $memo[$n] = fib($n - 1) + fib($n - 2);
}
echo fib(80), "\n";

$matrix = [[1, 2], [3, 4]];
foreach ($matrix as &$row) {
    foreach ($row as &$cell) $cell *= 10;
    unset($cell);
}
unset($row);
print_r($matrix);

$obj = ['list' => []];
$l = &$obj['list'];
$l[] = 'one';
$l[] = 'two';
echo count($obj['list']), "\n";
