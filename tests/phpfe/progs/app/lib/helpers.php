<?php
echo "helpers loaded\n";
$shared = 'set by helpers';
function greet(string $who): string { return "hello, $who"; }
function counter(): int { static $n = 0; return ++$n; }
