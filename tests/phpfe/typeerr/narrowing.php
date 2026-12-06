<?php
declare(strict_types=1);
// What a condition tells of a variable holds in the code it guards (until the variable changes); a value of no
// type there (dead code by the declared types) is not an error.
/** @param string $value */
function apply($value) {
    if (is_object($value) && isset($GLOBALS[get_class($value)])) {
        return get_class($value);
    }
    return $value instanceof Countable ? count($value) : 0;
}
function either(int|array $v): int {
    if (is_array($v)) {
        strlen($v); // error: strlen(): Argument #1 ($string) must be of type string, array given
        $v = count($v);
        strlen($v); // error: strlen(): Argument #1 ($string) must be of type string, int|array given
    }
    return $v;
}
function opt(?int $n): int {
    if ($n !== null) {
        return $n;
    }
    return 0;
}
function only_null(?int $n): void {
    if ($n === null) {
        strlen($n); // error: strlen(): Argument #1 ($string) must be of type string, null given
    }
}
