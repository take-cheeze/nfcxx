<?php
class Box {
    public $a = 1;
    public static $count = 3;
    protected $hidden = 'h';
    public function get($x) { return "get($x)"; }
    public static function make($x) { return "make($x)"; }
    public function __get($n) { return "magic $n"; }
}
$b = new Box;
$p = 'a';
echo $b->$p, " ", $b->{'a'}, " ", $b->{"$p"}, "\n";
$b->$p = 5;
$b->{'new prop'} = 'np';
echo $b->a, " ", $b->{'new prop'}, "\n";
$b->$p += 2;
echo $b->a, "\n";
$m = 'get';
echo $b->$m(1), " ", $b->{'g' . 'et'}(2), "\n";
$s = 'make';
echo Box::$s(3), " ", Box::{'make'}(4), "\n";
$sp = 'count';
echo Box::$$sp, "\n";
Box::$$sp = 10;
echo Box::$count, "\n";
var_dump(isset($b->$p), isset($b->{'nope'}), $b->{'nope'} ?? 'dflt');
unset($b->$p);
var_dump(isset($b->a));
echo $b->hidden, "\n";
$arr = ['k' => 'a'];
$c = new Box;
echo $c->{$arr['k']}, "\n";
$f = [$c, 'get'];
echo $f(9), "\n";
