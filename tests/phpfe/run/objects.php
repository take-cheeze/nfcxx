<?php
// Object dumps with visibility and inheritance (a private property redeclared in a subclass is a second one),
// typed properties, (array) and (object) casts, get_object_vars, the class introspection builtins.
class Base { public $a = 1; protected $b = [1]; private $c = 'base'; public int $typed; public ?string $n = null;
  function dumpMe() { var_dump($this); print_r($this); echo "\n"; var_dump(get_object_vars($this)); } }
class Kid extends Base { private $c = 'kid'; public $d = 2.5; }
$k = new Kid;
var_dump($k);
print_r($k); echo "\n";
$k->dumpMe();
var_dump(get_object_vars($k));
var_dump((array) new Base);
var_dump(count((array) $k));
foreach ($k as $p => $v) echo "$p ";
echo "\n";
try { echo $k->typed; } catch (Error $e) { echo $e->getMessage(), "\n"; }
$k->typed = 5;
try { $k->typed = "x"; } catch (TypeError $e) { echo $e->getMessage(), "\n"; }
$k->typed = "7";
var_dump($k->typed);
$o = (object) ['x' => 1, 'y' => [2]];
print_r($o); echo "\n";
echo $o->x, "\n";
var_dump($k instanceof Base, $k == clone $k, (string) 1.0);
class S { public static function make() { return new static; } }
class T extends S {}
echo get_class(T::make()), "\n";
var_dump(method_exists('Kid', 'dumpMe'), property_exists('Kid', 'd'), class_exists('kid'), is_a($k, 'Base'), is_subclass_of($k, 'Base'));
