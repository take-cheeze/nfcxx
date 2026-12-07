<?php
// Classes: properties, methods, constructors (with promotion), inheritance, abstract classes, interfaces, traits,
// static members, class constants, late static binding, magic methods, clone, instanceof, ?->, readonly.
interface Shape {
    const SIDES = 0;
    public function area(): float;
    public function name(): string;
}

abstract class Base implements Shape, Stringable {
    protected static int $count = 0;
    public function __construct(protected string $label = "shape") {
        static::$count++;
        self::register($this);
    }
    private static array $registry = [];
    private static function register(Shape $s): void { self::$registry[] = $s->name(); }
    public static function registry(): array { return self::$registry; }
    public static function count(): int { return static::$count; }
    public function name(): string { return static::class . "(" . $this->label . ")"; }
    public function __toString(): string { return sprintf("%s area=%.2f", $this->name(), $this->area()); }
    abstract public function area(): float;
    public static function create(...$args): static { return new static(...$args); }
}

trait Scales {
    private float $factor = 1.0;
    public function scale(float $f): static { $this->factor *= $f; return $this; }
    protected function f(): float { return $this->factor; }
}

final class Circle extends Base {
    use Scales;
    const SIDES = 1;
    public function __construct(private float $r) { parent::__construct("circle"); }
    public function area(): float { return M_PI * ($this->r * $this->f()) ** 2; }
}

class Rect extends Base {
    use Scales;
    const SIDES = 4;
    public function __construct(public readonly float $w, public readonly float $h) { parent::__construct("rect"); }
    public function area(): float { return $this->w * $this->h * $this->f() ** 2; }
    public function sides(): int { return static::SIDES; }
}

class Square extends Rect {
    public function __construct(float $side) { parent::__construct($side, $side); }
    public function name(): string { return "Square!" . parent::name(); }
}

$shapes = [new Circle(1.0), new Rect(2, 3), new Square(2)];
$shapes[1]->scale(2);
foreach ($shapes as $s) echo $s, "\n";
echo Base::count(), " ", count(Base::registry()), " ", implode(",", Base::registry()), "\n";
echo Circle::SIDES, Rect::SIDES, Shape::SIDES, $shapes[2]->sides(), "\n";
var_dump($shapes[2] instanceof Rect, $shapes[2] instanceof Shape, $shapes[0] instanceof Rect);
echo get_class($shapes[2]), " ", get_parent_class($shapes[2]), "\n";
try {
    $shapes[1]->w = 10;
} catch (Error $e) {
    echo get_class($e), ": ", $e->getMessage(), "\n";
}

class Point {
    public $tags = [];
    public function __construct(public int $x = 0, public int $y = 0, public ?Point $next = null) {}
    public function __clone() { $this->tags[] = "cloned"; }
    public function withX(int $x): static { $c = clone $this; $c->x = $x; return $c; }
}
$p = new Point(1, 2);
$q = $p->withX(5);
echo "$p->x $q->x ", count($q->tags), "\n";
$p->next = new Point(3, 4);
echo $p->next->x, " ", $p?->next?->next?->x ?? "none", "\n";
$p->tags[] = "a";
$p->tags[] = "b";
echo implode(",", $p->tags), "\n";
var_dump($p);
print_r($q);
echo "\n";
$o = new stdClass;
$o->a = 1;
$o->list[] = 5;
var_dump($o);
var_dump($p == new Point(1, 2), $p === $p, $q != $p);

class Magic {
    private array $data = [];
    public function __get($n) { echo "get $n\n"; return $this->data[$n] ?? null; }
    public function __set($n, $v) { echo "set $n\n"; $this->data[$n] = $v; }
    public function __isset($n) { return isset($this->data[$n]); }
    public function __unset($n) { unset($this->data[$n]); }
    public function __call($m, $args) { return "$m(" . implode(",", $args) . ")"; }
    public static function __callStatic($m, $args) { return "static $m"; }
    public function __invoke($x) { return $x * 2; }
}
$m = new Magic;
$m->color = "red";
echo $m->color, "\n";
var_dump(isset($m->color), isset($m->size));
unset($m->color);
var_dump(isset($m->color));
echo $m->doThing(1, 2), " ", Magic::other(), " ", $m(21), "\n";
echo implode(",", array_map($m, [1, 2])), "\n";

#[AllowDynamicProperties]
class ForwardingSet {
    public function __set($name, $value) {
        echo "forward $name\n";
        if ($value === null) throw new RuntimeException("missing value");
        if ($name === "first") $this->second = $value + 1;
        $this->$name = $value;
    }
}
$forwarding = new ForwardingSet;
try {
    $forwarding->first = null;
} catch (RuntimeException $error) {
    echo $error->getMessage(), "\n";
}
$forwarding->first = 42;
var_dump($forwarding->first, $forwarding->second);

class Counter implements Countable, IteratorAggregate {
    private $items = [];
    public function add($x): self { $this->items[] = $x; return $this; }
    public function count(): int { return count($this->items); }
    public function getIterator(): Iterator { return new Node2($this->items); }
}
class Node2 implements Iterator {
    private $i = 0;
    public function __construct(private array $v) {}
    public function current(): mixed { return $this->v[$this->i]; }
    public function key(): mixed { return $this->i; }
    public function next(): void { $this->i++; }
    public function rewind(): void { $this->i = 0; }
    public function valid(): bool { return $this->i < count($this->v); }
}
foreach (new Node2(['x', 'y']) as $k => $v) echo "$k=$v ";
echo "\n";
$c = (new Counter)->add(1)->add(2);
echo count($c), "\n";
foreach ($c as $v) echo $v; echo "\n";
