<?php
// printf/sprintf, number_format, round/floor/ceil/sqrt/abs/pow, float output in echo, print_r and var_dump.
printf("[%5d] [%-5s] [%05.2f] [%x] [%X] [%o] [%b] [%'*8s] [%+d] [%c] [%%] [%u]\n", 42, "ab", 3.14159, 255, 255, 8, 5, "hi", 3, 65, -1);
printf("[%05d] [%-6.2f] [%e] [%.3e] [%5.1s] [%2\$s %1\$s]\n", -3, 2.5, 1234.5, 0.00012, "hello", "x");
echo sprintf("%s is %d years and %.1f%%", "Tom", 30.9, 99.95), "\n";
echo sprintf("%08.3f|%-8d|%8s|%.0f", -3.14159, 7, "right", 2.5), "\n";
foreach ([0.0, -0.0, 1.25, -1.25, 1e-4, 1e-5, 999999.0, 999999.9, 1e100, 1e-300, INF, -INF, NAN] as $number) {
    printf("%g|%G|%h|%H|%.0g|%+012.3g|%-010g\n", $number, $number, $number, $number, $number, $number, $number);
}
echo vsprintf("%.53g | %.16G", [0.1, 1 / 7]), "\n";
printf("%e|%E|%f|%F\n", INF, -INF, NAN, INF);
echo number_format(1234567.891), " ", number_format(1234567.891, 2), " ", number_format(0.5), " ", number_format(-1234.567, 1), " ", number_format(-0.4), "\n";
echo round(2.5), " ", round(-2.5), " ", round(1.955, 2), " ", round(1234.5678, -2), " ", round(5.045, 2), " ", round(5.055, 2), "\n";
echo floor(-1.5), " ", ceil(-1.5), " ", sqrt(16), " ", sqrt(2), " ", abs(-5), " ", abs(-5.5), " ", pow(2, 10), " ", pow(2.0, 0.5), " ", pow(-8, 1/3), "\n";
$floats = [0.1, 0.7, 1/7, 100.0, 1e14, 1e15, 1e-4, 1e-5, 123456789.12345678, -0.0, 3.0e-10, 1.0E+25, 2**0.5, PHP_INT_MAX / 3];
foreach ($floats as $f) { echo $f, " | "; var_dump($f); }
print_r([1.5, true, false, null, "s", [2 => ["x"]]]);
echo "\n";
print_r(3.0); echo "\n"; print_r("str"); echo "\n";
var_dump([], [[]], ["a" => ["b" => ["c" => 1.25]]]);
var_dump(M_PI, INF, -INF, NAN, PHP_FLOAT_EPSILON, PHP_INT_SIZE);
