<?php
// functions declared where their statement runs, variable variables, $GLOBALS, func_get_args
if (!function_exists('helper')) {
    function helper($x) { return "helper($x)"; }
}
echo helper(1), "\n";
var_dump(function_exists('later'));
function outer() {
    function inner() { return "inner"; }
    return "outer";
}
echo outer(), " ", inner(), "\n";
var_dump(function_exists('inner'));
if (class_exists('Missing')) echo "no\n";
if (true) {
    class Late { public function hi() { return "late"; } }
}
echo (new Late)->hi(), "\n";

$name = "x";
$x = 10;
echo $$name, "\n";
$$name = 20;
echo $x, "\n";
$y = "dyn";
${"v_" . $y} = "built";
echo $v_dyn, "\n";

$counter = 1;
function bump() {
    $GLOBALS['counter']++;
    $GLOBALS['fresh'] = "new";
    return $GLOBALS['counter'];
}
echo bump(), " ", $counter, " ", $fresh, "\n";
function vv() {
    $a = 1;
    $n = 'a';
    $$n = 5;
    return $a;
}
echo vv(), "\n";
function args() {
    return func_num_args() . ":" . implode(",", func_get_args());
}
echo args(1, 2, 3), "\n";
$fn = 'helper';
echo $fn(2), "\n";
echo call_user_func('helper', 3), "\n";
