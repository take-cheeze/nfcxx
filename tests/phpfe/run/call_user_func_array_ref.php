<?php
// call_user_func_array with references in its array: by-reference parameters get them
function inj(&$block, &$parent = null, $prev = null) { $block['attrs']['theme'] = 't'; }
$b = ['attrs' => ['slug' => 'h']];
$p = null;
call_user_func_array('inj', array(&$b, &$p, null));
echo json_encode($b), "\n";
$cb = function (&$block) { $block['x'] = 1; };
$c = [];
call_user_func_array($cb, [&$c]);
echo json_encode($c), "\n";
$v = function () { return function (&$block, &$parent_block = null, $prev = null) { $block['y'] = 2; }; };
$f = $v();
$d = [];
call_user_func_array($f, array(&$d, &$p, null));
echo json_encode($d), "\n";
