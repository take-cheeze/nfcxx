<?php
class K { private $p = 5; function get() { return function () { return $this->p; }; } }
$f = Closure::bind(static function ($x) { return $x * 2; }, null, null);
echo $f(21), "\n";
$g = Closure::bind(function () { return $this->p; }, new K, K::class);
echo $g(), "\n";
