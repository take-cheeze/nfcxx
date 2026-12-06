<?php
// An exception's file and line are where it is made, also after an autoload ran another file and in a catch block
// reached from another file's throw.
spl_autoload_register(function ($c) { require __DIR__ . '/lib.php'; });
function where(Throwable $e): string { return basename($e->getFile()) . ':' . $e->getLine(); }
$e = new LibError('x');
echo where($e), "\n";
$e2 = new RuntimeException('after autoload');
echo where($e2), "\n";
try {
    lib_throw();
} catch (LibError $caught) {
    echo where($caught), "\n";
    $mine = new LogicException('in catch');
    echo where($mine), "\n";
}
try {
    try {
        lib_throw();
    } finally {
        $f = new LogicException('in finally');
        echo where($f), "\n";
    }
} catch (Exception $x) {
    echo get_class($x), "\n";
}
