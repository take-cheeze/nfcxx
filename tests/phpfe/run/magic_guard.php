<?php
// The guards of __get, __set, __isset and __unset: inside one, the same access to the same property of the same
// object is a plain one, as in php (wpdb's __set assigns $this->$name).
#[AllowDynamicProperties]
class Bag {
    private $hidden = 'h';
    public $log = [];
    public function __set($name, $value) {
        $this->log[] = "set $name";
        if ($name === 'skip') return;
        $this->$name = $value;      // plain: creates the property
    }
    public function __get($name) {
        $this->log[] = "get $name";
        return $this->$name ?? "default-$name"; // plain read inside __get
    }
    public function __isset($name) {
        $this->log[] = "isset $name";
        return isset($this->$name);
    }
    public function __unset($name) {
        $this->log[] = "unset $name";
        unset($this->$name);
    }
}
$b = new Bag;
$b->a = 1;
$b->a = 2;          // a exists now: no __set
$b->skip = 3;
var_dump($b->a, isset($b->skip), $b->skip, $b->hidden, $b->nothing);
var_dump(isset($b->a), isset($b->hidden), isset($b->zz));
unset($b->hidden);
var_dump(isset($b->hidden));
print_r($b->log);

// a guard is per object: another object's magic still runs
class Chain {
    public $next;
    public $seen = [];
    public function __get($n) {
        $this->seen[] = $n;
        return $this->next ? $this->next->$n : "end";
    }
}
$c = new Chain; $c->next = new Chain; $c->next->next = new Chain;
var_dump($c->x);
var_dump(count($c->seen), count($c->next->seen), count($c->next->next->seen));

// an exception out of __get leaves no guard behind
class Thrower {
    public $n = 0;
    public function __get($name) {
        if ($this->n++ === 0) throw new RuntimeException("first $name");
        return "second $name";
    }
}
$t = new Thrower;
try { $t->p; } catch (RuntimeException $e) { echo $e->getMessage(), "\n"; }
var_dump($t->p);
