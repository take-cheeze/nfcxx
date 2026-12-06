<?php
// The inline paths of integer and float operators: every edge falls back to the runtime with PHP's result.
$max = PHP_INT_MAX; $min = PHP_INT_MIN;
var_dump($max + 1, $min - 1, $max - -1, $min + -1, $max * 2, 3037000500 * 3037000500, -2147483648 * 2147483648);
var_dump(2147483647 * 2147483647, -2147483648 * -2147483648, 7 * -3, 0 - $min);
$i = $max; $i++; var_dump($i);
$i = $min; $i--; var_dump($i);
$j = $max; var_dump(++$j, $j);
$k = 5; var_dump($k++, $k, $k--, $k, --$k, ++$k);
var_dump(7 % 3, -7 % 2, 7 % -1, $min % -1, 7 % -3);
try { var_dump(1 % 0); } catch (DivisionByZeroError $e) { echo get_class($e), ": ", $e->getMessage(), "\n"; }
try { var_dump(1 / 0); } catch (DivisionByZeroError $e) { echo $e->getMessage(), "\n"; }
try { var_dump(1.5 / 0.0); } catch (DivisionByZeroError $e) { echo $e->getMessage(), "\n"; }
var_dump(6 / 3, 7 / 2, 7.0 / 2, 7 / 2.0, 1 + 1.5, 2.5 - 1, 2 * 0.5, 0.1 + 0.2);
$n = NAN;
var_dump($n == $n, $n != $n, $n < 1, $n > 1, $n <= 1, $n >= 1, 1 < $n, 1.0 == 1, 1 == 1.0, 2 <=> 1.5, 1 === 1.0, 1.0 === 1.0);
var_dump(INF > PHP_INT_MAX, -INF < PHP_INT_MIN, 3 < 3.5, 3.5 < 3, 3 <= 3.0, 3 >= 3.0);
var_dump(5 & 3, 5 | 3, 5 ^ 3, -1 & 0xff);
var_dump("5" + 3, "5" < 10, null + 1, true + 1, 1 == "1", "abc" == 0, [1] + [2, 3], "1e3" == "1000");
// references and typed values pass through the runtime
$a = 1; $r = &$a; $r += 5; $a *= 2; var_dump($a, $r);
$b = 10; $rb = &$b; $rb++; var_dump($b);
$x = 3; $y = &$x; $z = $x; $z++; var_dump($x, $y, $z);
// truthiness
foreach ([0, 1, -1, 0.0, 0.5, "", "0", "a", [], [0], null, true, false] as $v) echo $v ? "T" : "F";
echo "\n";
$c = 0; while ($c < 5) $c++; var_dump($c);
for ($f = 0.0; $f < 1.0; $f += 0.25) echo $f, " ";
echo "\n";
$s = 0; for ($q = 0; $q < 10; $q++) { if ($q % 2) continue; $s += $q; } var_dump($s);
var_dump(-0.0 == 0, 1 <=> 2, $max == $max + 0, $max === $max);
var_dump(PHP_INT_MAX + 1 == PHP_INT_MAX);
// the same operators inside a loop, where every inline path is on, over pairs of interesting operands
$vals = [0, 1, -1, 7, -7, 2147483647, -2147483648, 3037000500, PHP_INT_MAX, PHP_INT_MIN, 0.0, -0.0, 1.5, -2.5, NAN, INF,
         "3", "1.5", "abc", "", null, true, false];
foreach ($vals as $px) {
  foreach ($vals as $py) {
    $r = [];
    foreach (['+', '-', '*', '/', '%', '&', '|', '^', '<', '<=', '>', '>=', '==', '!=', '===', '!=='] as $op) {
      try {
        $r[] = match ($op) {
          '+' => $px + $py, '-' => $px - $py, '*' => $px * $py, '/' => $px / $py, '%' => $px % $py,
          '&' => $px & $py, '|' => $px | $py, '^' => $px ^ $py,
          '<' => $px < $py, '<=' => $px <= $py, '>' => $px > $py, '>=' => $px >= $py,
          '==' => $px == $py, '!=' => $px != $py, '===' => $px === $py, '!==' => $px !== $py,
        };
      } catch (Throwable $e) {
        $r[] = get_class($e);
      }
      if ($px < $py) $r[] = 'lt';
      if ($px >= $py) $r[] = 'ge';
    }
    echo var_export($px, true), ' ', var_export($py, true), ': ', json_encode($r, JSON_PARTIAL_OUTPUT_ON_ERROR), "\n";
  }
}
function typed(int $n, float $f): float {
  $acc = 0;
  for ($i = $n - 3; $i < $n; $i++) { $acc += $i; $acc -= 1; $acc *= 2; }
  $g = $f; $g /= 3; $g += $acc;
  $h = $n > 2 ? $n % 3 : -$n;
  return $g + $h;
}
var_dump(typed(5, 1.5), typed(PHP_INT_MAX, 0.25), typed(-4, -0.0));
