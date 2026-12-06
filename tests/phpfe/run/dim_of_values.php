<?php
class Coll implements ArrayAccess {
    private $items = [];
    const NAMES = ['a' => 'Alpha', 'b' => 'Beta'];
    function offsetExists($k): bool { return isset($this->items[$k]); }
    function offsetGet($k): mixed { return $this->items[$k] ?? null; }
    function offsetSet($k, $v): void { if ($k === null) $this->items[] = $v; else $this->items[$k] = $v; }
    function offsetUnset($k): void { unset($this->items[$k]); }
    function fill() {
        $this[] = 'first';
        $this['env'] = 'prod';
        $this['x'] = 1;
        unset($this['x']);
        return [$this['env'], isset($this['x']), isset($this['env']), count($this->items)];
    }
    function name($k) { return isset(self::NAMES[$k]) ? strtoupper(self::NAMES[$k]) : '?'; }
}
$c = new Coll;
var_dump($c->fill());
echo $c->name('a'), $c->name('z'), "\n";
echo ['x', 'y', 'z'][1], ((array) new ArrayObject([5]))[0] ?? 'n', "\n";
$o = (object) ['p' => 7];
echo ((array) $o)['p'], "\n";
echo strlen(Coll::NAMES['b']), "\n";
