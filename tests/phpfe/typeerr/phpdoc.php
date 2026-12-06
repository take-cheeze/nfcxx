<?php
// PHPDoc types (PHPStan and Psalm syntax) are trusted: PHP does not check them when the program runs, so a value can
// only be of the type the PHPDoc gives (no coercion), null aside (PHPStan's levels below 8).
/**
 * @param list<int> $xs
 * @param array<string, float> $m
 * @return non-empty-string
 */
function total(array $xs, array $m = []) { return "t"; }
total([1, 2]);
total(["a"]); // error: total(): Argument #1 ($xs) must be of type list<int> (PHPDoc), array<string> given
total([1], ["k" => 1]);
/** @param positive-int|null $n */
function count_to($n) {}
count_to(3);
count_to("3"); // error: count_to(): Argument #1 ($n) must be of type positive-int|null (PHPDoc), string given
/** @return int */
function num() { return "n"; } // error: num(): Return value must be of type int (PHPDoc), string returned
/** @var int $y */
$y = "str"; // error: string assigned to $y of @var type int
/** @param int $v */
function untyped($v) {}
untyped(null);
/**
 * @phpstan-type Options array{a: int}
 * @template T
 */
class Box {
    /** @param T $v @param Options $o */
    public function put($v, $o = []) {}
    /** @param callable(int): string $f */
    public function map($f) {}
}
(new Box)->put("anything", "not checked: an alias");
(new Box)->map("strlen");
(new Box)->map(5); // error: Box::map(): Argument #1 ($f) must be of type callable(int): string (PHPDoc), int given
/** @param int ...$n */
function ints(...$n) {}
ints(1, 2, "3"); // error: ints(): Argument #1 ($n) must be of type int (PHPDoc), string given
/**
 * @param string $s
 */
function native_mismatch(int $s) {} // error: native_mismatch(): PHPDoc type string of parameter $s is not a subtype of its native type int
