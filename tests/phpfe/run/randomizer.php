<?php
use Random\Randomizer;
$r = new Randomizer();
var_dump(get_class($r->engine));
$x = $r->getInt(1, 6); var_dump($x >= 1 && $x <= 6);
var_dump(strlen($r->getBytes(10)), strlen($r->getBytesFromString('abc', 5)));
$s = $r->shuffleArray([1, 2, 3, 4]); sort($s); var_dump($s === [1, 2, 3, 4]);
$k = $r->pickArrayKeys(['a' => 1, 'b' => 2, 'c' => 3], 2); var_dump(count($k), count(array_intersect($k, ['a', 'b', 'c'])));
$f = $r->getFloat(0, 1); var_dump($f >= 0 && $f < 1);
var_dump($r->nextInt() >= 0, \Random\IntervalBoundary::OpenOpen->name);
try { $r->getInt(5, 1); } catch (ValueError $e) { echo $e->getMessage(), "\n"; }
$m = new Randomizer(new Random\Engine\Mt19937(42)); $a = $m->getInt(0, 100); var_dump($a >= 0 && $a <= 100);
var_dump(str_split(strrev($r->shuffleBytes('aabb'))) !== null);
