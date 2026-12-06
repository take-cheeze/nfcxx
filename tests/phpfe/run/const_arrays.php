<?php
// literal arrays of literals are built once and shared: every evaluation must still give a fresh value
function make() { return ['a' => 1, 'b' => [1, 2, 3], 5 => -2.5, '7' => true, null, "x" . "y" => __DIR__ === dirname(__FILE__)]; }
for ($i = 0; $i < 3; $i++) {
    $a = make();
    $a['a'] += $i;
    $a['b'][] = $i;
    $a[] = 'new';
    echo json_like($a), "\n";
}
$b = make();
$c = $b;
$c['b'][0] = 99;
echo $b['b'][0], " ", $c['b'][0], "\n";
var_dump(make());
var_dump([-0, -9223372036854775807 - 1, 0.0, -0.0, "", "0"]);
function json_like($a) {
    $out = [];
    foreach ($a as $k => $v) $out[] = $k . "=" . (is_array($v) ? "[" . implode(",", $v) . "]" : var_export_s($v));
    return implode(" ", $out);
}
function var_export_s($v) { return is_bool($v) ? ($v ? "true" : "false") : (is_null($v) ? "null" : (string)$v); }
