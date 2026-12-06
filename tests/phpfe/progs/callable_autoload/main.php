<?php
// a callable naming a class not loaded yet (['C', 'm'] or 'C::m') loads it through the autoloaders
spl_autoload_register(function ($c) {
  echo "load $c\n";
  if (is_file(__DIR__ . "/$c.php")) require __DIR__ . "/$c.php";
});
$cb = ['Lazy', 'm'];
echo $cb(1), "\n";
var_dump(is_callable(['Missing', 'x']));
echo call_user_func('Later::n'), "\n";
// a file with no PHP code is its text
$r = include __DIR__ . '/data.txt';
var_dump($r);
