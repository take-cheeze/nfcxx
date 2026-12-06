<?php
// Packed lists (keys 0..n-1) and hashed arrays: inserts, unsets and lookups in a mixed, reproducible order.
$a = [];
$seed = 12345;
function rnd(int &$seed, int $m): int { $seed = ($seed * 1103515245 + 12345) % 2147483648; return $seed % $m; }
for ($step = 0; $step < 3000; $step++) {
  $op = rnd($seed, 7);
  $k = rnd($seed, 60);
  $key = rnd($seed, 3) == 0 ? "s$k" : $k;
  if ($op < 3) $a[$key] = $step;
  elseif ($op == 3) unset($a[$key]);
  elseif ($op == 4) $a[] = $step;
  elseif ($op == 5) array_pop($a);
  else { if (isset($a[$key])) $a[$key] += 1; }
}
echo count($a), " ", json_encode($a), "\n";
$l = [10, 20, 30, 40];
unset($l[3]);
$l[] = 50;      // key 4: the list is no longer 0..n-1
var_dump($l, array_key_last($l), isset($l[3]), $l[4] ?? null);
$m = [1, 2, 3];
unset($m[0]);
var_dump($m, $m[1], array_values($m), isset($m[0]));
$p = range(0, 9);
array_shift($p);
array_pop($p);
array_unshift($p, 'x');
var_dump($p, array_search(5, $p), in_array(9, $p));
$q = ['a' => 1, 0 => 'z', 'b' => 2];
unset($q['a']);
$q[] = 'n';
var_dump($q, array_keys($q));
$r = [];
$r[5] = 'five';
$r[] = 'six';
$r[0] = 'zero';
var_dump($r);
$s = [3 => 'c', 1 => 'a', 2 => 'b'];
ksort($s);
var_dump($s, $s[1]);
sort($s);
$s[] = 'd';
var_dump($s, $s[3]);
$big = range(0, 999);
for ($i = 0; $i < 1000; $i += 3) unset($big[$i]);
echo count($big), " ", array_sum($big), " ", $big[998] ?? 'none', " ", $big[999] ?? 'none', "\n";
$h = [];
for ($i = 0; $i < 500; $i++) $h["k$i"] = $i;
for ($i = 0; $i < 500; $i += 2) unset($h["k$i"]);
for ($i = 0; $i < 500; $i += 7) $h["k$i"] = -$i;
echo count($h), " ", array_sum($h), " ", implode(',', array_slice(array_keys($h), 0, 12)), "\n";
var_dump($h["k1"] ?? null, $h["k2"] ?? null, $h["k14"] ?? null, isset($h["k3"]), isset($h["k4"]));
