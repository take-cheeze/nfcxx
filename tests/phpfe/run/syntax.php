<?php
// Syntax the engine's parser takes and the lowering sees as the same tree: the alternative syntax of the control
// structures, ${...} interpolation, the short echo tag, magic constants, \-qualified names and case-insensitive calls.
function Twice(int $n): int { return $n * 2; }

$n = 3;
for ($i = 0; $i < $n; $i++):
  if ($i % 2 == 0):
    echo "even ${i}\n";
  elseif ($i == 1):
    echo "one {$i}\n";
  else:
    echo "odd\n";
  endif;
endfor;
while ($n > 0):
  $n--;
endwhile;
foreach ([1, 2] as $v):
  echo \twice($v), " ", TWICE($v), "\n";
endforeach;
switch ($n):
  case 0:
    echo "zero\n";
    break;
endswitch;
echo __LINE__, "\n";
function name_of() { return __FUNCTION__; }
echo name_of(), "|", __FUNCTION__, "|\n";
echo \strlen("abc"), \PHP_EOL;
$s = <<<EOT
  heredoc {$n} ${n}
    indented
  EOT;
echo $s, "\n";
?>
short <?= Twice(21) ?> tag
<?php echo TRUE, "|", False, "|", NULL, "\n";
