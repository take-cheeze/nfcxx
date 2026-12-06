<?php
function counter(int $from, int $to) {
  for ($i = $from; $i <= $to; $i++) yield $i;
  return "done";
}
foreach (counter(1, 3) as $k => $v) echo "$k=$v ";
echo "\n";
$g = counter(5, 6);
foreach ($g as $v) echo $v, " ";
echo $g->getReturn(), "\n";
function kv() { yield "a" => 1; yield "b" => 2; yield 10 => 3; yield 4; }
foreach (kv() as $k => $v) echo "$k=>$v ";
echo "\n";
function echoer() {
  $log = [];
  while (true) {
    $x = yield count($log);
    if ($x === null) break;
    $log[] = $x;
    echo "got $x\n";
  }
  return $log;
}
$e = echoer();
echo $e->current(), "\n";
echo $e->send("p"), "\n";
echo $e->send("q"), "\n";
$e->next();
var_dump($e->valid());
print_r($e->getReturn());
function inner() { $x = yield 1; echo "inner got $x\n"; yield 2; return 3; }
function outer() { $r = yield from inner(); echo "inner returned $r\n"; yield from [10 => "x", 11 => "y"]; yield 99; }
foreach (outer() as $k => $v) echo "$k: $v\n";
$o = outer(); $o->current(); $o->send("S"); 
function thrower() {
  try { yield 1; yield 2; } catch (Exception $ex) { echo "caught in gen: ", $ex->getMessage(), "\n"; yield 100; }
  finally { echo "finally\n"; }
}
$t = thrower();
echo $t->current(), "\n";
echo $t->throw(new Exception("boom")), "\n";
$t->next();
var_dump($t->valid());
function bad() { yield 1; throw new RuntimeException("from gen"); }
try { foreach (bad() as $v) echo "v=$v\n"; } catch (RuntimeException $ex) { echo "outside: ", $ex->getMessage(), "\n"; }
class Coll implements IteratorAggregate {
  public function __construct(private array $items) {}
  public function getIterator(): Generator { foreach ($this->items as $k => $i) yield $k => $i * 2; }
  public function lazy(): Generator { yield from $this->getIterator(); }
}
foreach (new Coll([1, 2, 3]) as $k => $v) echo "$k:$v ";
echo "\n", implode(",", iterator_to_array((new Coll([4, 5]))->lazy())), "\n";
$fib = function ($n) { [$a, $b] = [0, 1]; for ($i = 0; $i < $n; $i++) { yield $a; [$a, $b] = [$b, $a + $b]; } };
echo implode(" ", iterator_to_array($fib(10))), "\n";
$gen = (fn() => yield 5)();
echo $gen->current(), "\n";
function nested() { foreach (counter(1, 2) as $a) foreach (counter(1, 2) as $b) yield "$a$b"; }
echo implode(",", iterator_to_array(nested(), false)), "\n";
function deep($n) { if ($n > 0) { yield $n; yield from deep($n - 1); } }
echo implode(",", iterator_to_array(deep(5), false)), "\n";
$r = counter(1, 2);
try { foreach ($r as $x) {} foreach ($r as $x) {} } catch (Exception $ex) { echo get_class($ex), ": ", $ex->getMessage(), "\n"; }
