<?php
// User functions: recursion, defaults, declared before or after use, value semantics of arrays, typed parameters.
echo fib(20), " ", fact(20), " ", gcd(1071, 462), "\n";
function fib($n) { return $n < 2 ? $n : fib($n - 1) + fib($n - 2); }
function fact(int $n): int { return $n <= 1 ? 1 : $n * fact($n - 1); }
function gcd($a, $b) { while ($b != 0) { [$a, $b] = [$b, $a % $b]; } return $a; }
function greet($who = "you", $punct = "!") { return "hi $who$punct"; }
echo greet(), " ", greet("Bob"), " ", greet("Al", "?"), "\n";
function modify(array $arr) { $arr[] = 99; return $arr; }
$orig = [1]; $new = modify($orig);
echo count($orig), " ", count($new), "\n";
function noret() { }
var_dump(noret());
function early($x) { if ($x) { return "yes"; } echo "no-path "; }
var_dump(early(1), early(0));
function typed(int $i, float $f, string $s, bool $b, ?int $n = null) { var_dump($i, $f, $s, $b, $n); }
typed("42", 3, 1.5, 1);
typed(7.0, "2.5", 10, "", 5);
function ret_float(): float { return 1; }
var_dump(ret_float());
function counter($n) { $out = []; for ($i = 0; $i < $n; $i++) $out[] = $i * $i; return $out; }
echo implode(" ", counter(6)), "\n";
function hanoi($n, $from, $to, $via) {
  if ($n == 0) return 0;
  return hanoi($n - 1, $from, $via, $to) + 1 + hanoi($n - 1, $via, $to, $from);
}
echo hanoi(10, "A", "C", "B"), "\n";
function Mixed_Case() { return "case-insensitive"; }
echo MIXED_CASE(), "\n";
