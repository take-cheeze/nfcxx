<?php
// next(), end() and the like move the pointer of their own copy of an array, never of one it was copied from.
class H {
    public $p = [10, 20];
    public $it = [];
    function run() {
        $n = count($this->it);
        $this->it[$n] = $this->p;
        do {
            $c = current($this->it[$n]);
            echo "cur $c\n";
        } while (false !== next($this->it[$n]));
        unset($this->it[$n]);
    }
}
$h = new H;
$h->run();
$h->run();
$a = [1, 2, 3];
$b = $a;
next($b);
next($b);
var_dump(current($a), current($b));
$c = $a;
end($a);
var_dump(current($c), current($a));
