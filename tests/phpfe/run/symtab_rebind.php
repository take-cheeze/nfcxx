<?php
// compact(), extract() and get_defined_vars() see a variable after global, static, =& and foreach by reference
$page = 1;
$pages = ['a'];
function f() {
    global $page, $pages, $nope;
    return compact('page', 'pages', 'nope');
}
echo json_encode(f()), "\n";
function g() {
    static $n = 0;
    $n++;
    $arr = [1, 2];
    $x = 5;
    $y = &$x;
    $y = 6;
    foreach ($arr as &$it) $it *= 10;
    unset($it);
    foreach ($arr as &$last) {}
    extract(['x' => 7]);
    return compact('n', 'x', 'y', 'arr', 'last');
}
echo json_encode([g(), g()]), "\n";
function h() {
    global $page;
    $page = 2;
    $v = get_defined_vars();
    return $v;
}
echo json_encode([h(), $page]), "\n";
