<?php
// String literals, escapes, interpolation, heredoc and nowdoc, concatenation, the string builtins.
$name = "World"; $n = 3; $arr = ["k" => "v", 2 => "two"]; $list = [10, 20];
echo "Hello, $name!\n", 'single $name\n', "\n";
echo "tab\there \"q\" \\ \$name \x41\101\u{1F600} {$name}s\n";
echo "arr: $arr[k] $arr[2] $list[1] {$arr['k']} {$list[0]}\n";
$s = <<<EOT
  Heredoc $name
    indented {$n}
  end\tX
  EOT;
echo $s, "|\n";
echo <<<'NOW'
Nowdoc $name\n
NOW;
echo "\n", strlen("hello"), " ", strtoupper("abc"), " ", strtolower("ABC"), " ", ucfirst("php"), " ", strrev("abc"), "\n";
echo substr("abcdef", 1, 3), " ", substr("abcdef", -2), " ", substr("abc", 5), "|", substr("abcdef", 1, -2), "\n";
echo str_repeat("ab", 3), " ", strpos("hello", "l"), " ", var_export_like(strpos("hello", "z")), " ", str_contains("hay", "a") ? "y" : "n", "\n";
echo str_pad("5", 3, "0", STR_PAD_LEFT), " ", str_pad("x", 5, "-", STR_PAD_BOTH), " ", str_pad("ab", 5), "|\n";
echo trim("  pad  "), "|", implode(",", explode(" ", "a b  c")), "|", implode(str_split("abcde", 2)), "\n";
echo ord("A"), " ", chr(66), " ", dechex(255), " ", "abc"[1], " ", "abc"[-1], "\n";
$t = "x"; $t .= "y"; $t .= 1; $t .= 1.5; $t .= true; $t .= null; echo $t, "\n";
$c = "Az"; $c++; $z = "zz"; $z++; $d = "a9"; $d++; echo "$c $z $d\n";
function var_export_like($v) { return $v === false ? "false" : (string)$v; }
