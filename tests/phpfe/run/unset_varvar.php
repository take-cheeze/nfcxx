<?php
// unset($$name), as Blade's compiled component views do
function f(array $attrs) {
  $a = 1; $b = 2; $c = 3;
  foreach ($attrs as $k) unset($$k);
  var_dump(isset($a), isset($b), $c, array_keys(get_defined_vars()));
}
f(['a', 'b', 'zz']);
$x = 5; $name = 'x';
unset($$name);
var_dump(isset($x));
$__defined = ['p' => 1];
$p = 'v';
foreach ($__defined as $__key => $__value) {
  if (array_key_exists($__key, get_defined_vars())) unset($$__key);
}
var_dump(isset($p));
