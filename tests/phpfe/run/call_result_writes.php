<?php
class Bag implements ArrayAccess {
  public array $d = [];
  public function offsetExists($k): bool { return isset($this->d[$k]); }
  public function offsetGet($k): mixed { return $this->d[$k] ?? null; }
  public function offsetSet($k, $v): void { echo "set $k\n"; $this->d[$k] = $v; }
  public function offsetUnset($k): void { unset($this->d[$k]); }
}
class App { public Bag $b; public $o; function __construct() { $this->b = new Bag; $this->o = new stdClass; } function bag() { return $this->b; } function obj() { return $this->o; } static function inst() { static $i; return $i ??= new App; } }
$a = App::inst();
$a->bag()['x'] = 1;
App::inst()->bag()['y'] = 2;
App::inst()->obj()->list[] = 5;
App::inst()->obj()->list[] = 6;
print_r($a->b->d);
print_r($a->o);
function arr() { return [1, 2]; }
arr()[] = 3;
echo count(arr()), "\n";
