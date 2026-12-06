<?php
final class T {
    private static ?ArrayObject $r;
    private static int $n;
    static function set(?ArrayObject $x) { self::$r = $x ?? new ArrayObject([1]); }
    static function get() { return self::$r ??= new ArrayObject([2]); }
    static function has() { return isset(self::$r); }
    static function bad() { return self::$n; }
}
var_dump(T::has());
echo count(T::get()), "\n";
T::set(null);
var_dump(T::has(), count(T::get()));
try { T::bad(); } catch (Error $e) { echo $e->getMessage(), "\n"; }
var_dump(isset(T::$zz), T::$zz ?? "dflt", empty(T::$r));
