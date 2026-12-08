<?php
// a call with ...$xs: the arguments before it still go by reference to by-reference parameters
class A {
    public function el(&$out, $x, $d = 0, $a = []) { $out .= "[$x $d]"; }
    public function go($args) {
        $o = '';
        $this->el($o, 'a', 1, ...array_values($args));
        $this->el($o, 'b', ...[2]);
        $this->el($o, 'c');
        return $o;
    }
    public function forward($args) {
        return spread_receiver($this, ...$args);
    }
}
function spread_receiver($receiver, ...$args) {
    return get_class($receiver) . ': ' . implode(',', $args);
}
function f(&$o, ...$r) { $o .= implode(',', $r); }
$s = ''; f($s, ...[1, 2]); echo $s, "\n";
echo (new A)->go([['k' => 1]]), "\n";
echo (new A)->forward(['x', 'y']), "\n";
function byval($x, ...$r) { $x[] = 9; return count($x) + count($r); }
$arr = ['k' => [1, 2]];
echo byval($arr['k'], ...[1, 2]), "\n";
$copy = $arr;
$copy['k'][] = 3;
echo json_encode($arr), json_encode($copy), "\n";
$cb = 'f';
$t = '';
$cb($t, ...['x', 'y']);
echo $t, "\n";
