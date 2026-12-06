<?php
declare(strict_types=1);
// strict_types=1: a native type accepts its own values (and int where float is expected), nothing else.
function f(int $a, string $b = "x", ?float $c = null): int { return $a; }
f(1, "s", 2);
f("1"); // error: f(): Argument #1 ($a) must be of type int, string given
f(1, 2); // error: f(): Argument #2 ($b) must be of type string, int given
f(1, "s", "2.5"); // error: f(): Argument #3 ($c) must be of type ?float, string given
f(); // error: Too few arguments to function f(), 0 passed and at least 1 expected
f(1, d: 2); // error: Unknown named parameter $d
f(b: "s", a: 1);
strlen(5); // error: strlen(): Argument #1 ($string) must be of type string, int given
strlen("a", "b"); // error: strlen() expects exactly 1 argument, 2 given
str_repeat(times: "3", string: "a"); // error: str_repeat(): Argument #2 ($times) must be of type int, string given
$x = 5;
$x = "five";
f($x); // int|string: one of them is accepted
function g(): string { return 5; } // error: g(): Return value must be of type string, int returned
function h(int $n = null) { return $n; }
h(null);
