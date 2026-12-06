<?php
// Object programs: a linked list, closures bound to objects (Closure::bind, call), the errors of abstract classes,
// interfaces, visibility and unknown members, sorting objects, new with a class name in a variable.
class Node { public $next = null; public function __construct(public $val) {} }
class LinkedList implements Countable {
    private ?Node $head = null;
    private int $n = 0;
    public function push($v): void {
        $node = new Node($v);
        if (!$this->head) { $this->head = $node; }
        else { $c = $this->head; while ($c->next) $c = $c->next; $c->next = $node; }
        $this->n++;
    }
    public function count(): int { return $this->n; }
    public function toArray(): array { $o = []; for ($c = $this->head; $c; $c = $c->next) $o[] = $c->val; return $o; }
    public function map(callable $f): static { $l = new static; foreach ($this->toArray() as $v) $l->push($f($v)); return $l; }
}
$l = new LinkedList; foreach ([3, 1, 2] as $v) $l->push($v);
echo count($l), " ", implode(",", $l->map(fn($x) => $x * $x)->toArray()), "\n";

class Temp { public function __construct(private float $c) {}
  public function getF() { return $this->c * 9 / 5 + 32; }
  public function bound() { return function () { return $this->c; }; } }
$t = new Temp(100);
echo $t->getF(), " ", ($t->bound())(), "\n";
$peek = function () { return $this->c; };
echo Closure::bind($peek, $t, Temp::class)(), "\n";
echo $peek->call(new Temp(5)), "\n";
abstract class A { abstract function f(); }
try { new A; } catch (Error $e) { echo $e->getMessage(), "\n"; }
interface I {}
try { $x = new I; } catch (Error $e) { echo $e->getMessage(), "\n"; }
class P { private $secret = 1; protected function prot() {} }
try { echo (new P)->secret; } catch (Error $e) { echo $e->getMessage(), "\n"; }
try { (new P)->prot(); } catch (Error $e) { echo $e->getMessage(), "\n"; }
try { (new P)->nope(); } catch (Error $e) { echo $e->getMessage(), "\n"; }
try { P::nope(); } catch (Error $e) { echo $e->getMessage(), "\n"; }
try { echo P::C; } catch (Error $e) { echo $e->getMessage(), "\n"; }
try { new Nope; } catch (Error $e) { echo $e->getMessage(), "\n"; }
$objs = [new Node(3), new Node(1), new Node(2)];
usort($objs, fn($a, $b) => $a->val <=> $b->val);
echo implode(" ", array_map(fn($o) => $o->val, $objs)), "\n";
echo implode(",", array_column([['id' => 1, 'n' => 'a'], ['id' => 2, 'n' => 'b']], 'n', 'id')), "\n";
$cls = 'Node'; $o = new $cls(9); echo $o->val, " ", $o::class, "\n";
