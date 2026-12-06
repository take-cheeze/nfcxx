<?php
// No strict_types: the scalar coercions are PHP's; arrays, objects and (for PHP functions) null are not coerced.
function f(int $a): string { return $a; }
f("1");
f(1.5);
f(true);
f([1]); // error: f(): Argument #1 ($a) must be of type int, array<int> given
f(null); // error: f(): Argument #1 ($a) must be of type int, null given
strlen(5);
strlen(null);
strlen([]); // error: strlen(): Argument #1 ($string) must be of type string, array given
final class Plain {}
class Str { public function __toString(): string { return "s"; } }
strlen(new Str);
strlen(new Plain); // error: strlen(): Argument #1 ($string) must be of type string, Plain given
function arr(): array { return "a"; } // error: arr(): Return value must be of type array, string returned
