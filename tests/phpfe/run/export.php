<?php
enum Suit: string { case Hearts = 'H'; }
class P { public $a = 1; protected $b = [1.5, null]; private $c = 'x\'y'; }
var_export([1.0, 0.1, 1e100, -0.0, -INF, "a\0b", "it's", 'back\\slash', true, null, PHP_INT_MIN, [], ['k' => ['n' => 2]]]);
echo "\n";
var_export(new P);
echo "\n";
var_export((object)['x' => [], 'y' => (object)[]]);
echo "\n";
var_export(Suit::Hearts);
echo "\n";
$s = var_export(['a' => 1], true);
echo strlen($s), "\n";
