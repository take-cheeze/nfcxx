<?php
class Z { function fill(&$x, $v) { $x = $v; return 1; } function val($x) { return $x; } }
$z = new Z; $list = [];
foreach ([1, 2] as $v) $z->fill($list[], $v * 10);
print_r($list);
try { $z->val($list[]); } catch (Error $e) { echo $e->getMessage(), "\n"; }
