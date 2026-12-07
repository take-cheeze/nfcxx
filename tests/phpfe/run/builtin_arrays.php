<?php
// builtins over arrays of subjects (substr_replace, str_ireplace), array_walk_recursive; each twice (a builtin's
// dispatcher is remembered after its first call)
for ($k = 0; $k < 2; $k++) {
  var_dump(substr_replace(["abc", "x" => "def", "ghij"], "X", 1, 1), substr_replace("abc", "X", 1, 1));
  var_dump(substr_replace(["abc", "def", "ghij"], ["1", "2"], [0, 1], [1]));
  var_dump(str_ireplace("A", "z", ["k" => "aA", "b", [1]], $cnt), $cnt, str_ireplace("A", "z", "aAa"));
  $a = [1, 'q' => [2, [3, 4]], 5];
  array_walk_recursive($a, function (&$v, $key, $m) { $v = "$key:" . ($v * $m); }, 10);
  echo json_encode($a), strlen("x"), count([1]), "\n";
}
