<?php
// if/elseif/else, loops, break and continue with levels, switch with fallthrough and loose matching.
for ($i = 0; $i < 20; $i++) {
  if ($i % 15 == 0) echo "FizzBuzz";
  elseif ($i % 3 == 0) echo "Fizz";
  else if ($i % 5 == 0) echo "Buzz";
  else echo $i;
  echo $i < 19 ? "," : "\n";
}
$n = 0;
while (true) { if (++$n > 5) break; if ($n == 3) continue; echo $n; }
echo "\n";
$k = 10;
do { echo $k--, " "; } while ($k > 7);
echo "\n";
for ($i = 0, $j = 10; $i < $j; $i += 3, $j -= 3) echo "$i-$j ";
echo "\n";
for ($i = 0; $i < 3; $i++) {
  for ($j = 0; $j < 3; $j++) {
    if ($j == 1) continue 2;
    if ($i == 2) break 2;
    echo "$i$j ";
  }
}
echo "\n";
foreach ([1, "2", 3.0, "x", null, true] as $v) {
  switch ($v) {
    case 1: echo "one "; break;
    case 2: echo "two ";
    case 3: echo "three(or fall) "; break;
    case "x": echo "ex "; continue 2;
    default: echo "default ";
  }
  echo "| ";
}
echo "\n";
$x = 5;
switch (true) { case $x > 10: echo "big\n"; break; case $x > 1: echo "mid\n"; break; default: echo "small\n"; }
$i = 0;
for (;;) { if ($i++ >= 3) break; }
echo $i, "\n";
for ($i = 0; $i < 3; print($i++)) ;
echo "\n";
