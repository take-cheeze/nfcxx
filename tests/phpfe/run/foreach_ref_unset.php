<?php
// unset() of elements while an array is walked by reference
$h = ['n' => 'x', 0 => 1];
foreach ($h as $k => &$v) {
    if ($k === 'n') { unset($h[$k]); continue; }
    $v = 2;
}
unset($v);
echo json_encode($h), "\n";
$h = ['n' => 'x', 0 => 1];
foreach ($h as $k => &$v) {
    $v = 3;
}
unset($v);
echo json_encode($h), "\n";
$h = ['n' => 'x', 0 => 1, 1 => 5];
foreach ($h as $k => &$v) {
    if ($k === 0) unset($h['n']);
    $v = 4;
}
unset($v);
echo json_encode($h), "\n";
// a later element unset: skipped; earlier ones: the loop goes on where it was
$h = [1, 2, 3, 4, 5];
foreach ($h as $k => &$v) {
    if ($k === 1) unset($h[3]);
    if ($k === 4) { unset($h[0], $h[1]); }
    $v *= 10;
    echo $k, ' ';
}
unset($v);
echo json_encode($h), "\n";
$h = ['a' => 1, 'b' => 2, 'c' => 3];
foreach ($h as $k => &$v) {
    unset($h[$k]);
    echo $k, ' ';
}
echo json_encode($h), "\n";
