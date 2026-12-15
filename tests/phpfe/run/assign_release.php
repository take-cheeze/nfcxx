<?php
$x = 1; $r = &$x; $a = [&$r]; $a = null; $r = 5; echo $x, "\n";
$b = [1, 2]; $b = $b; $b[] = 3; echo count($b), "\n";
$c = [1]; $d = $c; $c = [9]; echo $d[0], $c[0], "\n";
