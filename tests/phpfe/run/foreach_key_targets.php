<?php
// foreach with a property, an element or a static property as the key target (the value is assigned first)
class Stub { public $class; public $position; public static $k; }
$stub = new Stub();
foreach (['a' => 1, 'b' => 2] as $stub->class => $stub->position) {
  echo $stub->class, '=', $stub->position, "\n";
}
var_dump($stub);
$keys = [];
foreach ([10 => 'x', 20 => 'y'] as $keys[] => $v) echo $v;
echo "\n";
var_dump($keys);
$m = [];
foreach (['p' => 'q'] as $m['key'] => $m['val']);
var_dump($m);
foreach (['s' => 1] as Stub::$k => $unused);
var_dump(Stub::$k);
$o = new stdClass;
foreach ([3 => [1, 2]] as $o->k => [$a, $b]) echo "$o->k $a $b\n";
