<?php
// Small whole programs: quicksort, n-queens, a binary tree in arrays, matrix product, mandelbrot, collatz, roman numerals.
function quicksort(array $a): array {
  if (count($a) < 2) return $a;
  $pivot = array_shift($a);
  $left = $right = [];
  foreach ($a as $x) { if ($x < $pivot) $left[] = $x; else $right[] = $x; }
  return array_merge(quicksort($left), [$pivot], quicksort($right));
}
echo implode(" ", quicksort([33, 4, 15, 8, 42, 16, 23, 1, 4])), "\n";

function queens($n, $row = 0, $cols = [], $d1 = [], $d2 = []) {
  if ($row == $n) return 1;
  $count = 0;
  for ($c = 0; $c < $n; $c++) {
    if (isset($cols[$c]) || isset($d1[$row + $c]) || isset($d2[$row - $c + $n])) continue;
    $cols[$c] = $d1[$row + $c] = $d2[$row - $c + $n] = true;
    $count += queens($n, $row + 1, $cols, $d1, $d2);
    unset($cols[$c], $d1[$row + $c], $d2[$row - $c + $n]);
  }
  return $count;
}
echo "queens(8) = ", queens(8), "\n";

function insert($tree, $v) {
  if ($tree === null) return ["v" => $v, "l" => null, "r" => null];
  if ($v < $tree["v"]) $tree["l"] = insert($tree["l"], $v); else $tree["r"] = insert($tree["r"], $v);
  return $tree;
}
function inorder($t) { return $t === null ? [] : array_merge(inorder($t["l"]), [$t["v"]], inorder($t["r"])); }
function depth($t) { return $t === null ? 0 : 1 + max(depth($t["l"]), depth($t["r"])); }
$t = null;
foreach ([50, 30, 70, 20, 40, 60, 80, 35] as $v) $t = insert($t, $v);
echo implode(",", inorder($t)), " depth ", depth($t), "\n";

function matmul($a, $b) {
  $n = count($a); $m = count($b[0]); $k = count($b);
  $c = [];
  for ($i = 0; $i < $n; $i++) for ($j = 0; $j < $m; $j++) {
    $s = 0;
    for ($x = 0; $x < $k; $x++) $s += $a[$i][$x] * $b[$x][$j];
    $c[$i][$j] = $s;
  }
  return $c;
}
foreach (matmul([[1, 2], [3, 4]], [[5, 6], [7, 8]]) as $row) echo implode(" ", $row), "\n";

for ($y = -1.2; $y <= 1.2; $y += 0.3) {
  $line = "";
  for ($x = -2.0; $x <= 0.6; $x += 0.08) {
    $zr = $zi = 0.0; $i = 0;
    while ($zr * $zr + $zi * $zi < 4 && $i < 50) { $t2 = $zr * $zr - $zi * $zi + $x; $zi = 2 * $zr * $zi + $y; $zr = $t2; $i++; }
    $line .= $i == 50 ? "#" : ($i > 5 ? "+" : ".");
  }
  echo $line, "\n";
}

$best = 0; $arg = 0;
for ($n = 1; $n < 3000; $n++) {
  $steps = 0;
  for ($m = $n; $m != 1; $steps++) $m = $m % 2 ? 3 * $m + 1 : $m / 2;
  if ($steps > $best) { $best = $steps; $arg = $n; }
}
echo "collatz $arg $best\n";

function roman(int $n): string {
  $map = ["M" => 1000, "CM" => 900, "D" => 500, "CD" => 400, "C" => 100, "XC" => 90, "L" => 50, "XL" => 40, "X" => 10, "IX" => 9, "V" => 5, "IV" => 4, "I" => 1];
  $out = "";
  foreach ($map as $sym => $val) while ($n >= $val) { $out .= $sym; $n -= $val; }
  return $out;
}
foreach ([1994, 2024, 3999, 4] as $y) printf("%4d = %s\n", $y, roman($y));

$memo = [];
function lcs($a, $b) {
  $m = strlen($a); $n = strlen($b);
  $dp = array_fill_n($m + 1, array_fill_n($n + 1, 0));
  for ($i = 1; $i <= $m; $i++)
    for ($j = 1; $j <= $n; $j++)
      $dp[$i][$j] = $a[$i - 1] === $b[$j - 1] ? $dp[$i - 1][$j - 1] + 1 : max($dp[$i - 1][$j], $dp[$i][$j - 1]);
  return $dp[$m][$n];
}
function array_fill_n($n, $v) { $r = []; while ($n-- > 0) $r[] = $v; return $r; }
echo "lcs ", lcs("AGGTAB", "GXTXAYB"), "\n";
$words = ["banana", "Apple", "cherry", "apple", "10", "9"];
sort($words); echo implode(" ", $words), "\n";
$freq = [];
foreach (str_split("mississippi") as $ch) $freq[$ch] = ($freq[$ch] ?? 0) + 1;
foreach ($freq as $ch => $c) echo "$ch$c";
echo "\n";
