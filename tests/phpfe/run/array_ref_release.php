<?php
// A reference a by-reference foreach leaves in an array stops being one once its other holders are gone: a copy of an
// array that shares it (made while the loop variable was alive) gets its value (zend_array_dup).
function store($a) { $a['ns'] = 'n'; return $a; }
function reg1() { $args = [['m' => 'x']]; foreach ($args as $key => &$g) { $g = ['m' => 'GET']; } return store($args); }
function reg2() { $args = [['m' => 'x']]; foreach ($args as $key => &$g) { $g = ['m' => 'GET']; } unset($g); return store($args); }
function reg3() { $args = [['m' => 'x']]; foreach ($args as $key => &$g) { $g = ['m' => 'GET']; } $b = $args; $b['ns'] = 1; return $b; }
foreach (['reg1', 'reg2', 'reg3'] as $f) {
  $ep = $f(); $c = $ep; $c[0]['m'] = 'CHANGED'; echo $f, json_encode($ep), "\n";
}

class S9 {
  public $ep = [];
  function register_route($route, $route_args) {
    $route_args['namespace'] = 'n';
    $this->ep[$route] = $route_args;
  }
}
function reg($s, $route, $args) {
  $args = [$args];
  foreach ($args as $key => &$g) { $g = array_merge(['methods' => 'GET'], $g); }
  $s->register_route($route, $args);
}
$s = new S9;
reg($s, 'a', ['callback' => 'f']);
$e = $s->ep;
foreach ($e as $r => &$h) { foreach ($h as $k => &$x) { if ($k === 'namespace') continue; $x['methods'] = 'CHANGED'; } }
unset($h, $x);
echo json_encode($s->ep), "\n";
