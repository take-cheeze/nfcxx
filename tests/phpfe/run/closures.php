<?php
// Closures, arrow functions, `use` by value and by reference, callables and the builtins that take them.
$x = 10;
$add = function ($y) use ($x) { return $x + $y; };
$x = 20;
echo $add(5), "\n";

$count = 0;
$inc = function () use (&$count) { $count++; };
$inc(); $inc(); $inc();
echo "count=$count\n";

$mul = 3;
$times = fn($v) => $v * $mul;
echo implode(",", array_map($times, [1, 2, 3])), "\n";

$nested = fn($a) => fn($b) => $a + $b + $mul;
echo $nested(1)(2), "\n";

function twice(callable $f, $v) { return $f($f($v)); }
echo twice(fn($n) => $n * 2, 5), "\n";
echo twice('strtoupper', "abc"), "\n";

function sum(...$nums) { return array_sum($nums); }
echo sum(1, 2, 3, 4), "\n";
$s = 'sum';
echo $s(5, 6), "\n";
echo call_user_func('sum', 1, 1), "\n";
echo call_user_func_array('sum', [2, 2, 2]), "\n";

$strlen = strlen(...);
echo $strlen("hello"), "\n";
$sumc = sum(...);
echo $sumc(7, 8), "\n";

$list = [5, 3, 8, 1];
usort($list, fn($a, $b) => $a <=> $b);
echo implode(" ", $list), "\n";
$evens = array_filter([1, 2, 3, 4, 5, 6], fn($v) => $v % 2 == 0);
print_r($evens);
echo array_reduce([1, 2, 3], fn($c, $i) => $c + $i, 100), "\n";

$counter = function () {
    static $n = 0;
    return ++$n;
};
echo $counter(), $counter(), $counter(), "\n";

function make_counter() {
    $c = 0;
    return [function () use (&$c) { return ++$c; }, function () use (&$c) { return $c; }];
}
[$next, $get] = make_counter();
$next(); $next();
echo $get(), "\n";
var_dump($add instanceof Closure);
var_dump(is_callable($add), is_callable('nope'), is_callable('strlen'));
$fns = ['a' => fn() => 'A', 'b' => fn() => 'B'];
foreach ($fns as $k => $f) echo $k, $f(), " ";
echo "\n";
$arr = [3, 1, 2];
array_walk($arr, function (&$v, $k) { $v = $v * 10 + $k; });
print_r($arr);
$compose = fn(callable ...$fs) => fn($x) => array_reduce($fs, fn($acc, $f) => $f($acc), $x);
echo $compose('trim', 'strrev', 'strtoupper')("  abc "), "\n";
var_dump($inc);
