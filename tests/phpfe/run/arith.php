<?php
// Integer and float arithmetic, overflow to float, division and modulo rules, **, the bit operators.
$a = 7; $b = 2;
echo $a + $b, " ", $a - $b, " ", $a * $b, " ", $a / $b, " ", $a % $b, " ", $a ** $b, "\n";
echo 10 / 5, " ", -7 % 3, " ", 7 % -3, " ", -7.5 % 2, " ", 2 ** -1, " ", 2 ** 63, " ", -2 ** 2, "\n";
echo PHP_INT_MAX + 1, " ", PHP_INT_MIN - 1, " ", PHP_INT_MAX * 2, " ", intdiv(17, 5), "\n";
echo 6 & 3, " ", 6 | 3, " ", 6 ^ 3, " ", ~6, " ", 1 << 10, " ", -16 >> 2, " ", 1 << 64, "\n";
echo 0.1 + 0.2, " ", 1 / 3, " ", 1e100, " ", -1.5e-7, " ", 2.5 * 4, " ", 1e15, " ", 123456789012345.678, "\n";
echo "5" + "5.5", " ", "3" * "4", " ", "1e3" + 1, " ", +"-7", " ", -"2.5", "\n";
var_dump(0.1 + 0.2, 1e15, 7.0, -0.0, 1.5e300 * 1e10, 10 / 4, 10 / 5, PHP_INT_MAX + 1);
$i = PHP_INT_MAX; $i++; var_dump($i);
$x = 10; $x += 5; $x -= 3; $x *= 2; $x /= 4; var_dump($x);
$y = 17; $y %= 5; $y **= 3; $y <<= 2; $y >>= 1; $y |= 1; $y &= 0xff; $y ^= 0b1010; var_dump($y);
var_dump(0x1F, 0o17, 017, 0b1101, 1_000_000, 9223372036854775807, 9223372036854775808);
