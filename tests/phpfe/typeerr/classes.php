<?php
declare(strict_types=1);
interface Shape { public function area(): float; }
class Rect implements Shape {
    public int $w = 0;
    /** @var list<int> */
    public array $sides = [];
    public function __construct(public readonly string $name = "r") {}
    public function area(): float { return $this->w * 2; }
    public function grow(int $by): static { $this->w += $by; return $this; }
}
final class Circle {}
class Square extends Rect {}
function show(Shape $s): float { return $s->area(); }
function rect(Rect $r): Rect { return $r; }
show(new Rect);
show(new Square);
show(new Circle); // error: show(): Argument #1 ($s) must be of type Shape, Circle given
rect(new Square);
$r = new Rect;
$r->w = "3"; // error: Cannot assign string to property Rect::$w of type int
$r->sides = ["a"]; // error: Cannot assign array<string> to property Rect::$sides of type list<int> (PHPDoc)
$r->sides = [1, 2];
$r->grow("x"); // error: Rect::grow(): Argument #1 ($by) must be of type int, string given
$r->grow(1)->grow(2.5); // error: Rect::grow(): Argument #1 ($by) must be of type int, float given
new Rect(5); // error: Rect::__construct(): Argument #1 ($name) must be of type string, int given
function maybe(Rect $r): void {}
function any(Shape $s): void { maybe($s); }
