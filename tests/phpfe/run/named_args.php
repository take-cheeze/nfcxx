<?php
function f($a, $b = 2, $c = 3) { return "a=$a b=$b c=$c"; }
echo f(1, c: 9), "\n";
echo f(c: 7, a: 0), "\n";
echo f(...['a' => 5, 'b' => 6]), "\n";
function v($first, ...$rest) { return $first . ' ' . json($rest); }
echo v(1, 2, x: 3, y: 4), "\n";
class P {
    public function __construct(public int $x = 0, public int $y = 0, public string $label = 'p') {}
    public function move(int $dx = 0, int $dy = 0): static { return new static($this->x + $dx, $this->y + $dy, $this->label); }
    public static function at(int $x, int $y) { return new self(y: $y, x: $x); }
    public function __call($name, $args) { return $name . ':' . json($args); }
}
$p = new P(label: 'q', y: 4);
echo $p->x, ",", $p->y, ",", $p->label, "\n";
$q = $p->move(dy: 3);
echo $q->x, ",", $q->y, ",", $q->label, "\n";
$r = P::at(y: 1, x: 2);
echo $r->x, ",", $r->y, "\n";
echo $p->magic(1, key: 'v'), "\n";
echo str_pad('x', 5, pad_type: STR_PAD_LEFT), "|\n";
echo json(array_filter([1, 0, 2, null], mode: ARRAY_FILTER_USE_KEY, callback: fn($k) => $k > 1)), "\n";
echo call_user_func_array('f', ['b' => 'B', 'a' => 'A']), "\n";
$cl = function (int $n, string $sep = '-') { return str_repeat('x', $n) . $sep; };
echo $cl(sep: '+', n: 3), "\n";
echo implode(separator: ',', array: [1, 2]), "\n";
try { f(b: 1); } catch (ArgumentCountError $e) { echo $e->getMessage(), "\n"; } // @phpstan-ignore-line
try { f(1, d: 1); } catch (Error $e) { echo $e->getMessage(), "\n"; } // @phpstan-ignore-line
try { f(1, a: 1); } catch (Error $e) { echo $e->getMessage(), "\n"; }
print_r(function ($a, ...$more) {});
function json($a) { $o = []; foreach ($a as $k => $v) $o[] = "$k=$v"; return '[' . implode(',', $o) . ']'; }
