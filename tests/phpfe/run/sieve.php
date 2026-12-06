<?php
// A prime sieve, a word count and a bubble sort: arrays in loops.
function sieve(int $n): array {
  $is = array_fill_like($n + 1, true);
  $is[0] = $is[1] = false;
  for ($i = 2; $i * $i <= $n; $i++)
    if ($is[$i])
      for ($j = $i * $i; $j <= $n; $j += $i) $is[$j] = false;
  $out = [];
  foreach ($is as $k => $v) if ($v) $out[] = $k;
  return $out;
}
function array_fill_like($n, $v) { $a = []; for ($i = 0; $i < $n; $i++) $a[$i] = $v; return $a; }
$p = sieve(100);
echo count($p), ": ", implode(" ", $p), "\n";
$text = "the quick brown fox jumps over the lazy dog the end";
$counts = [];
foreach (explode(" ", $text) as $w) { $counts[$w] = ($counts[$w] ?? 0) + 1; }
foreach ($counts as $w => $c) if ($c > 1) echo "$w=$c\n";
$data = [5, 2, 9, 1, 5, 6];
$n = count($data);
for ($i = 0; $i < $n - 1; $i++)
  for ($j = 0; $j < $n - $i - 1; $j++)
    if ($data[$j] > $data[$j + 1]) { $t = $data[$j]; $data[$j] = $data[$j + 1]; $data[$j + 1] = $t; }
echo implode(",", $data), "\n";
$grid = [];
for ($r = 0; $r < 3; $r++) for ($c = 0; $c < 3; $c++) $grid[$r][$c] = $r * 3 + $c;
foreach ($grid as $row) echo implode(" ", $row), "\n";
$grid[1][1] += 100; $grid[2][] = "x"; $grid[0][0]++;
echo json_like($grid), "\n";
function json_like($v) {
  if (!is_array($v)) return is_string($v) ? "\"$v\"" : (string)$v;
  $parts = [];
  foreach ($v as $k => $x) $parts[] = "$k:" . json_like($x);
  return "{" . implode(",", $parts) . "}";
}
