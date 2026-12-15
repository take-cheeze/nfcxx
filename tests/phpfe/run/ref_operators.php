<?php
// Operators on references (the variables of top-level code are references to the globals): the inline paths read and
// write through them, and overflow, the integer fast paths and the float paths give PHP's results.
$i = 5; $r = &$i; $r++; $i += 3; $i--;
echo $i, " ", $r, "\n";
$m = PHP_INT_MAX - 1; $m++; $m++; var_dump($m);
$k = PHP_INT_MIN + 1; $k--; $k--; var_dump($k);
$a = 1; $b = &$a; $c = $a + $b; $d = $a & $b; $e = $a < $b; var_dump($c, $d, $e);
for ($j = 0; $j < 5; $j++) { $s = $j * 2 + $j; $t = $j & 3; }
echo $s, " ", $t, "\n";
$u = 3; $v = &$u; for ($q = 0; $q < 3; $q++) { $v *= 2; $v -= 1; } echo $u, "\n";
$f = 1.5; $g = &$f; $h = $f + 2; $x = $g < 3; var_dump($h, $x);
$str = "5"; $n2 = &$str; $z = $n2 + 1; var_dump($z);
