<?php
// The optional parameters of common builtins.
echo count([1, [2, 3], [4, [5]]], COUNT_RECURSIVE), "\n";
echo round(2.5, 0, PHP_ROUND_HALF_EVEN), round(3.5, 0, PHP_ROUND_HALF_EVEN), round(2.5, 0, PHP_ROUND_HALF_DOWN), round(-2.5, 0, PHP_ROUND_HALF_DOWN), round(2.5, 0, PHP_ROUND_HALF_ODD), round(1.55, 1, PHP_ROUND_HALF_EVEN), "\n";
echo intval("ff", 16), " ", intval("0x1A", 16), " ", intval("0x1A", 0), " ", intval("012", 0), " ", intval("101", 2), " ", intval("-7f", 16), "\n";
print_r(array_keys(["a" => 1, "b" => "1", "c" => 2], 1));
print_r(array_keys(["a" => 1, "b" => "1", "c" => 2], 1, true));
print_r(array_reverse([5 => "a", "x" => "b", 9 => "c"], true));
print_r(array_slice([3 => "a", 7 => "b", 9 => "c"], 1, 2, true));
var_dump(strpos("abcabc", "b", 2), strpos("abcabc", "b", -2), strrpos("abcabc", "b", -3), strrpos("abcabc", "b", 3), strrpos("abcabc", "c", -1));
echo number_format(1234567.891, 2, ',', '.'), " ", number_format(1234.5, 1, '.', ' '), " ", number_format(0.5, 0, '', ''), "\n";
$x = ["10", "9", "1e1", "abc", "B"];
sort($x, SORT_STRING);
echo implode(",", $x), "\n";
$x = ["img12", "img10", "IMG2", "img1"];
sort($x, SORT_NATURAL | SORT_FLAG_CASE);
echo implode(",", $x), "\n";
rsort($x, SORT_STRING);
echo implode(",", $x), "\n";
$y = ["3", 20, "100"];
sort($y, SORT_NUMERIC);
echo implode(",", $y), "\n";
class K { function m() {} static function s() {} function __invoke() {} }
var_dump(is_callable("strlen", false, $nm), $nm);
var_dump(is_callable([new K, "m"], false, $nm), $nm);
var_dump(is_callable("K::s", false, $nm), $nm);
var_dump(is_callable(new K, false, $nm), $nm);
var_dump(is_callable("nope", true));
echo str_replace(["a", "b"], "x", "aabbc", $cnt), " ", $cnt, "\n";
echo substr_count("hello hello hello", "hello", 3), substr_count("hello hello hello", "hello", 3, 11), "\n";
echo strrchr("a/b/c", "/", true), "\n";
$t = tempnam(sys_get_temp_dir(), "oa");
file_put_contents($t, "0123456789", 0, null);
echo file_get_contents($t, false, null, 3), " ", file_get_contents($t, false, null, 2, 4), " ", file_get_contents($t, false, null, -3), "\n";
print_r(file($t, 0, null));
unlink($t, null);
