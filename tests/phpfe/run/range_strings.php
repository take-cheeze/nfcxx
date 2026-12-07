<?php
$cases = [["a", "e"], ["a", "e", 2], ["Z", "W"], ["1", "3"], ["5", "1", 2], ["1", "13"], ["1", "a"], ["0.5", "2"],
    ["ab", "ad"], [1, "5"], ["2", 5], ["a", "e", 1.0], ["10", "1", 3], ["1.5", "3", 0.5]];
foreach ($cases as $c) echo json_encode($c), " => ", json_encode(range(...$c)), "\n";
echo strlen(implode('', range("\x80", "\xFF"))), "\n";
echo bin2hex(implode('', range("\x00", "\x05"))), "\n";
