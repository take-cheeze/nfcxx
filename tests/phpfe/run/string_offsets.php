<?php
// Writing a byte of a string: $s[i] = 'c'.
$s = "hello";
$s[0] = 'J';
$s[-1] = 'y';
echo $s, "\n";
$s[8] = '!';
var_dump($s);
$t = $s;
$t[1] = 'E';
echo $s, " ", $t, "\n";
$a = ['k' => 'abc'];
$a['k'][1] = 'X';
echo $a['k'], "\n";
$s = 'xyz';
$s['1'] = 'Q';
$r = ($s[2] = 'W');
echo $s, " ", $r, "\n";
function f(string &$p) { $p[0] = strtoupper($p[0]); }
$w = 'word';
f($w);
echo $w, "\n";
try { $s[] = 'a'; } catch (Error $e) { echo get_class($e), ": ", $e->getMessage(), "\n"; }
try { $s[0] = ''; } catch (Error $e) { echo get_class($e), ": ", $e->getMessage(), "\n"; }
for ($i = 0, $b = str_repeat('-', 4); $i < 4; $i++) $b[$i] = chr(65 + $i);
echo $b, "\n";
