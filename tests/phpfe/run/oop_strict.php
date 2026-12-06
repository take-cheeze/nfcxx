<?php
declare(strict_types=1);
// strict_types with classes: private constructors and named constructors, readonly value objects, ArrayAccess,
// class constants holding arrays, static array properties, define/const, keyed destructuring.
final class Money {
    private function __construct(public readonly int $cents, public readonly string $cur) {}
    public static function of(int $c, string $cur = 'USD'): self { return new self($c, $cur); }
    public function add(Money $o): self {
        if ($o->cur !== $this->cur) throw new InvalidArgumentException("currency mismatch");
        return new self($this->cents + $o->cents, $this->cur);
    }
    public function __toString(): string { return sprintf("%d.%02d %s", intdiv($this->cents, 100), $this->cents % 100, $this->cur); }
}
echo Money::of(150)->add(Money::of(275)), "\n";
try { Money::of(1)->add(Money::of(1, 'EUR')); } catch (InvalidArgumentException $e) { echo $e->getMessage(), "\n"; }
try { Money::of("5"); } catch (TypeError $e) { echo $e->getMessage(), "\n"; } // @phpstan-ignore-line
try { new Money(1, 'x'); } catch (Error $e) { echo $e->getMessage(), "\n"; }

class Registry implements ArrayAccess {
    private array $items = [];
    public function offsetExists(mixed $k): bool { return isset($this->items[$k]); }
    public function offsetGet(mixed $k): mixed { return $this->items[$k] ?? null; }
    public function offsetSet(mixed $k, mixed $v): void { if ($k === null) $this->items[] = $v; else $this->items[$k] = $v; }
    public function offsetUnset(mixed $k): void { unset($this->items[$k]); }
}
$r = new Registry;
$r['a'] = 1; $r[] = 2;
echo $r['a'], isset($r['a']) ? 'y' : 'n', isset($r['zz']) ? 'y' : 'n', "\n";
unset($r['a']);
echo $r['a'] ?? 'gone', "\n";

class Cfg { const DEFAULTS = ['a' => 1, 'b' => [2, 3]]; public static $cache = []; }
echo Cfg::DEFAULTS['b'][1], "\n";
Cfg::$cache['x'] = 5; Cfg::$cache['y'][] = 6;
echo json(Cfg::$cache), "\n";
function json($a) { return implode(";", array_map(fn($k, $v) => "$k=" . (is_array($v) ? implode(",", $v) : $v), array_keys($a), $a)); }
$f = static fn() => isset($this);
var_dump($f());
const GREETING = "hi";
define('NAME', 'bob');
echo GREETING, " ", NAME, " ", constant('NAME'), defined('NAME') ? 1 : 0, "\n";
echo str_repeat("=", 3), PHP_EOL;
['a' => $aa, 'b' => [$b1, $b2]] = Cfg::DEFAULTS;
echo "$aa $b1 $b2\n";
$gen = ['x' => ['y' => ['z' => 1]]];
echo $gen['x']['y']['z'] ?? 0, $gen['q']['y'] ?? 'd', "\n";
echo "{$r['zz']}" === '' ? "empty\n" : "no\n";
