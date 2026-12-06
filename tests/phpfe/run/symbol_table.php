<?php
function f($a, $b = 2) {
  $c = "x";
  $arr = compact('a', ['b', 'c']);
  print_r($arr);
  $n = extract(['d' => 4, 'a' => 'over', '1bad' => 0, 'e' => 5], EXTR_SKIP);
  echo $n, " ", $d, " ", $a, " ", $e, "\n";
  extract(['a' => 'A'], EXTR_PREFIX_ALL, 'p');
  echo $p_a, "\n";
  $v = get_defined_vars();
  ksort($v);
  echo implode(",", array_keys($v)), "\n";
}
f(1);
$top = 1;
extract(['g1' => 'global']);
echo $g1, " ", count(compact('top', 'g1')), "\n";
class W { function h() { $x = 1; return compact('x') + ['self' => [&$this, 'h']]; } }
echo count((new W)->h()), "\n";
