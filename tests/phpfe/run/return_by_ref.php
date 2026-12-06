<?php
class Reg {
  private array $items = ['a' => [1]];
  public function &get(string $k) { if (!isset($this->items[$k])) $this->items[$k] = []; return $this->items[$k]; }
  public function dump() { echo json_encode($this->items), "\n"; }
  public static function &stat() { static $s = 0; return $s; }
}
$r = new Reg;
$a = &$r->get('a');
$a[] = 2;
$b = &$r->get('b');
$b['x'] = 'y';
$c = $r->get('a');  // a copy
$c[] = 99;
$r->dump();
$s = &Reg::stat(); $s++; $s++;
echo Reg::stat(), "\n";
function &counter() { static $n = 0; $n++; return $n; }
$x = &counter(); $x += 10;
echo counter(), "\n";
function &notref() { return 5; }
$y = &notref(); echo $y, "\n";
function plain() { return [1, 2]; }
$z = &plain(); $z[] = 3; echo count($z), "\n";
$f = function &(array &$arr) { return $arr[0]; };
$data = [1, 2];
$first = &$f($data);
$first = 100;
echo implode(",", $data), "\n";
function inner_ref() { $v = &counter(); return $v; }
echo inner_ref(), " ", counter(), "\n";
