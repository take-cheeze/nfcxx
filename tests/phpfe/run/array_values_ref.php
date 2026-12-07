<?php
// array_values, array_merge and array_slice keep a reference that has other holders (Requests' Hooks::dispatch
// unpacks array_values([&$url, &$headers, ...]) into the hook)
function before(&$url, &$h) { $url .= '?x'; $h['Cookie'] = 'c'; }
function dispatch($parameters) { $parameters = array_values($parameters); before(...$parameters); }
function req() { $url = 'u'; $h = []; dispatch([&$url, &$h]); var_dump($url, $h); }
req();
$x = 1; $a = ['k' => &$x]; $m = array_merge($a, [2]); $m['k'] = 5; echo $x, "\n";
$y = 1; $b = [&$y, 2]; $s = array_slice($b, 0, 1); $s[0] = 7; echo $y, "\n";
function t() { $z = 1; $c = [&$z]; unset($z); $v = array_values($c); $v[0] = 3; echo $c[0], "\n"; }
t();
function t2() { $z = 1; $c = [&$z]; unset($z); $v = $c; $v[0] = 3; echo $c[0], "\n"; }
t2();
