<?php
interface Greeter { public function greet(string $n): string; }
abstract class Base { public function __construct(protected int $k = 1) {} abstract public function v(): int; }
function make($x) {
  return new class($x) extends Base {
    private $extra = [1, 2];
    public function v(): int { return $this->k * 10 + count($this->extra); }
    public static function s() { return static::class === self::class ? "same" : "diff"; }
  };
}
$a = make(3); $b = make(4);
echo $a->v(), " ", $b->v(), " ", get_class($a) === get_class($b) ? "one class" : "two", "\n";
echo $a instanceof Base ? "base" : "no", " ", $a::s(), "\n";
$g = new class implements Greeter { public function greet(string $n): string { return "hi $n"; } };
echo $g->greet("bob"), " ", $g instanceof Greeter ? "yes" : "no", "\n";
echo str_contains(get_class($g), "Greeter@anonymous") ? "named" : get_class($g), "\n";
echo str_contains(get_class(new class {}), "class@anonymous") ? "plain" : "?", "\n";
$o = new class { public $p = 5; public function __toString(): string { return "obj" . $this->p; } };
echo "$o\n";
for ($i = 0; $i < 3; $i++) $objs[] = new class { public static $n = 0; function __construct() { self::$n++; } };
echo $objs[0]::$n, "\n";
