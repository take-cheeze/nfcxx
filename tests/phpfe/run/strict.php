<?php
declare(strict_types=1);
function half(float $x): float { return $x / 2; }
echo half(5), "\n";   // int to float widens in strict mode
function label(string $s): string { return "<$s>"; }
echo label("ok"), "\n";
