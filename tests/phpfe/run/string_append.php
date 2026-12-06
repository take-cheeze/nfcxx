<?php
// `.=` appends in place while no other value holds the string; every copy keeps its own bytes.
$s = '';
for ($i = 0; $i < 5; $i++) $s .= $i;
$t = $s;             // a copy: later appends must not show through it
$s .= 'x';
$u = $s;
$s .= 'yz';
var_dump($s, $t, $u, strlen($t), strlen($u));
$a = ['k' => 'p'];
$a['k'] .= 'q';
$b = $a;
$a['k'] .= 'r';
var_dump($a, $b);
$r = 'ref';
$q = &$r;
$q .= '1';
$r .= '2';
var_dump($r, $q);
function grow(string $p): string { $p .= '!'; return $p; }
$base = 'base';
$g1 = grow($base);
$base .= '?';
$g2 = grow($base);
var_dump($base, $g1, $g2);
$o = new stdClass;
$o->v = 'o';
$o->v .= 'k';
$keep = $o->v;
$o->v .= 'ay';
var_dump($o->v, $keep);
$n = 'n';
$n .= 5;
$n .= 1.5;
$n .= true;
$n .= null;
var_dump($n);
$h = str_repeat('a', 3);
$parts = [];
for ($i = 0; $i < 3; $i++) { $h .= $i; $parts[] = $h; }
var_dump($parts, implode('|', $parts));
$big = '';
for ($i = 0; $i < 100000; $i++) $big .= chr(65 + $i % 26);
var_dump(strlen($big), substr($big, -5), md5($big));
$x = "a";
$y = "{$x}b";
$y .= "c";
var_dump($x, $y, "$y$x");
$f = 'file';
$g = $f;
$f .= '.txt';
var_dump(file_exists($g), $g, $f, $g === 'file');
