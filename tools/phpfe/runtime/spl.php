<?php
// The SPL classes the runtime does not implement in C, written in PHP. scripts/php-build.sh compiles this file once
// (php_file_spl) and the driver runs it before the program (phprt_run_prelude), so the classes are there from the start.
// They follow php's documented behaviour for what programs use; var_dump shows their private state, not php's.

interface SeekableIterator extends Iterator {
    public function seek(int $offset): void;
}

interface OuterIterator extends Iterator {
    public function getInnerIterator(): ?Iterator;
}

interface RecursiveIterator extends Iterator {
    public function hasChildren(): bool;
    public function getChildren(): ?RecursiveIterator;
}

interface SplObserver {
    public function update(SplSubject $subject): void;
}

interface SplSubject {
    public function attach(SplObserver $observer): void;
    public function detach(SplObserver $observer): void;
    public function notify(): void;
}

class ArrayIterator implements SeekableIterator, ArrayAccess, Countable {
    const STD_PROP_LIST = 1;
    const ARRAY_AS_PROPS = 2;
    private $__a;
    private $__k = [];
    private $__i = 0;
    private $__f = 0;

    public function __construct(array|object $array = [], int $flags = 0) {
        $this->__a = is_array($array) ? $array : ($array instanceof ArrayObject || $array instanceof ArrayIterator ? $array->getArrayCopy() : get_object_vars($array));
        $this->__f = $flags;
        $this->__k = array_keys($this->__a);
    }
    public function offsetExists(mixed $key): bool { return isset($this->__a[$key]); }
    public function offsetGet(mixed $key): mixed {
        if (!array_key_exists($key, $this->__a)) {
            trigger_error(is_int($key) ? "Undefined array key $key" : "Undefined array key \"$key\"", E_USER_WARNING);
            return null;
        }
        return $this->__a[$key];
    }
    public function offsetSet(mixed $key, mixed $value): void {
        if ($key === null) {
            $this->__a[] = $value;
            $this->__k[] = array_key_last($this->__a);
        } else {
            if (!array_key_exists($key, $this->__a)) $this->__k[] = $key;
            $this->__a[$key] = $value;
        }
    }
    public function offsetUnset(mixed $key): void { unset($this->__a[$key]); }
    public function append(mixed $value): void { $this->offsetSet(null, $value); }
    public function getArrayCopy(): array { return $this->__a; }
    public function count(): int { return count($this->__a); }
    public function getFlags(): int { return $this->__f; }
    public function setFlags(int $flags): void { $this->__f = $flags; }
    public function rewind(): void {
        $this->__k = array_keys($this->__a);
        $this->__i = 0;
    }
    public function valid(): bool {
        while ($this->__i < count($this->__k) && !array_key_exists($this->__k[$this->__i], $this->__a)) $this->__i++;
        return $this->__i < count($this->__k);
    }
    public function current(): mixed { return $this->valid() ? $this->__a[$this->__k[$this->__i]] : null; }
    public function key(): string|int|null { return $this->valid() ? $this->__k[$this->__i] : null; }
    public function next(): void { $this->__i++; }
    public function seek(int $offset): void {
        if ($offset < 0 || $offset >= count($this->__a)) throw new OutOfBoundsException("Seek position $offset is out of range");
        $this->rewind();
        $this->__i = $offset;
    }
    public function asort(int $flags = SORT_REGULAR): bool { asort($this->__a, $flags); $this->__k = array_keys($this->__a); return true; }
    public function ksort(int $flags = SORT_REGULAR): bool { ksort($this->__a, $flags); $this->__k = array_keys($this->__a); return true; }
    public function uasort(callable $callback): bool { uasort($this->__a, $callback); $this->__k = array_keys($this->__a); return true; }
    public function uksort(callable $callback): bool { uksort($this->__a, $callback); $this->__k = array_keys($this->__a); return true; }
    public function natsort(): bool { natsort($this->__a); $this->__k = array_keys($this->__a); return true; }
    public function natcasesort(): bool { natcasesort($this->__a); $this->__k = array_keys($this->__a); return true; }
    public function __get($name) { return $this->__a[$name] ?? null; }
    public function __set($name, $value) { $this->offsetSet($name, $value); }
    public function __isset($name) { return isset($this->__a[$name]); }
    public function __unset($name) { unset($this->__a[$name]); }
    public function __serialize(): array { return [$this->__f, $this->__a, []]; }
    public function __unserialize(array $data): void { $this->__f = $data[0]; $this->__a = $data[1]; $this->__k = array_keys($this->__a); }
    public function __debugInfo() { return ['storage' => $this->__a]; }
}

class RecursiveArrayIterator extends ArrayIterator implements RecursiveIterator {
    const CHILD_ARRAYS_ONLY = 4;
    public function hasChildren(): bool {
        $c = $this->current();
        return is_array($c) || (is_object($c) && !($this->getFlags() & self::CHILD_ARRAYS_ONLY));
    }
    public function getChildren(): ?RecursiveArrayIterator { return new static($this->current(), $this->getFlags()); }
}

class ArrayObject implements IteratorAggregate, ArrayAccess, Countable {
    const STD_PROP_LIST = 1;
    const ARRAY_AS_PROPS = 2;
    private $__a;
    private $__f;
    private $__c;

    public function __construct(array|object $array = [], int $flags = 0, string $iteratorClass = ArrayIterator::class) {
        $this->__a = is_array($array) ? $array : ($array instanceof ArrayObject || $array instanceof ArrayIterator ? $array->getArrayCopy() : get_object_vars($array));
        $this->__f = $flags;
        $this->__c = $iteratorClass;
    }
    public function offsetExists(mixed $key): bool { return isset($this->__a[$key]); }
    public function offsetGet(mixed $key): mixed {
        if (!array_key_exists($key, $this->__a)) {
            trigger_error(is_int($key) ? "Undefined array key $key" : "Undefined array key \"$key\"", E_USER_WARNING);
            return null;
        }
        return $this->__a[$key];
    }
    public function offsetSet(mixed $key, mixed $value): void {
        if ($key === null) $this->__a[] = $value;
        else $this->__a[$key] = $value;
    }
    public function offsetUnset(mixed $key): void { unset($this->__a[$key]); }
    public function append(mixed $value): void { $this->__a[] = $value; }
    public function getArrayCopy(): array { return $this->__a; }
    public function exchangeArray(array|object $array): array {
        $old = $this->__a;
        $this->__a = is_array($array) ? $array : ($array instanceof ArrayObject || $array instanceof ArrayIterator ? $array->getArrayCopy() : get_object_vars($array));
        return $old;
    }
    public function count(): int { return count($this->__a); }
    public function getFlags(): int { return $this->__f; }
    public function setFlags(int $flags): void { $this->__f = $flags; }
    public function getIterator(): Iterator { $c = $this->__c; return new $c($this->__a); }
    public function getIteratorClass(): string { return $this->__c; }
    public function setIteratorClass(string $iteratorClass): void { $this->__c = $iteratorClass; }
    public function asort(int $flags = SORT_REGULAR): bool { return asort($this->__a, $flags); }
    public function ksort(int $flags = SORT_REGULAR): bool { return ksort($this->__a, $flags); }
    public function uasort(callable $callback): bool { return uasort($this->__a, $callback); }
    public function uksort(callable $callback): bool { return uksort($this->__a, $callback); }
    public function natsort(): bool { return natsort($this->__a); }
    public function natcasesort(): bool { return natcasesort($this->__a); }
    public function __get($name) {
        if ($this->__f & self::ARRAY_AS_PROPS) return $this->offsetGet($name);
        trigger_error("Undefined property: " . static::class . "::\$$name", E_USER_WARNING);
        return null;
    }
    public function __set($name, $value) { $this->__a[$name] = $value; }
    public function __isset($name) { return isset($this->__a[$name]); }
    public function __unset($name) { unset($this->__a[$name]); }
    public function __serialize(): array { return [$this->__f, $this->__a, [], null]; }
    public function __unserialize(array $data): void { $this->__f = $data[0]; $this->__a = $data[1]; $this->__c = $data[3] ?? ArrayIterator::class; }
    public function __debugInfo() { return ['storage' => $this->__a]; }
}

class SplObjectStorage implements Countable, Iterator, ArrayAccess {
    private $__o = [];
    private $__d = [];
    private $__i = 0;

    public function attach(object $object, mixed $info = null): void {
        $h = spl_object_id($object);
        $this->__o[$h] = $object;
        $this->__d[$h] = $info;
    }
    public function detach(object $object): void {
        $h = spl_object_id($object);
        unset($this->__o[$h], $this->__d[$h]);
    }
    public function contains(object $object): bool { return isset($this->__o[spl_object_id($object)]); }
    public function addAll(SplObjectStorage $storage): int {
        foreach ($storage as $i => $o) $this->attach($o, $storage[$o]);
        return count($this->__o);
    }
    public function removeAll(SplObjectStorage $storage): int {
        foreach ($storage as $o) $this->detach($o);
        return count($this->__o);
    }
    public function removeAllExcept(SplObjectStorage $storage): int {
        foreach ($this->__o as $o) if (!$storage->contains($o)) $this->detach($o);
        return count($this->__o);
    }
    public function getHash(object $object): string { return spl_object_hash($object); }
    public function count(int $mode = COUNT_NORMAL): int { return count($this->__o); }
    public function offsetExists($object): bool { return $this->contains($object); }
    public function offsetGet($object): mixed {
        $h = spl_object_id($object);
        if (!isset($this->__o[$h])) throw new UnexpectedValueException('Object not found');
        return $this->__d[$h];
    }
    public function offsetSet($object, mixed $info = null): void { $this->attach($object, $info); }
    public function offsetUnset($object): void { $this->detach($object); }
    public function rewind(): void { $this->__i = 0; }
    public function valid(): bool { return $this->__i < count($this->__o); }
    public function key(): int { return $this->__i; }
    public function current(): object {
        $k = array_keys($this->__o);
        if (!isset($k[$this->__i])) throw new RuntimeException('Called current() on invalid iterator');
        return $this->__o[$k[$this->__i]];
    }
    public function next(): void { $this->__i++; }
    public function getInfo(): mixed {
        $k = array_keys($this->__o);
        return isset($k[$this->__i]) ? $this->__d[$k[$this->__i]] : null;
    }
    public function setInfo(mixed $info): void {
        $k = array_keys($this->__o);
        if (isset($k[$this->__i])) $this->__d[$k[$this->__i]] = $info;
    }
    public function __debugInfo() {
        $s = [];
        foreach ($this->__o as $h => $o) $s[] = ['obj' => $o, 'inf' => $this->__d[$h]];
        return ['storage' => $s];
    }
}

final class WeakMap implements ArrayAccess, Countable, IteratorAggregate {
    private $__o = [];
    private $__d = [];

    public function offsetExists($object): bool { return isset($this->__d[spl_object_id($object)]); }
    public function offsetGet($object): mixed {
        $h = spl_object_id($object);
        if (!array_key_exists($h, $this->__d)) throw new Error('Object ' . get_class($object) . '#' . $h . ' not contained in WeakMap');
        return $this->__d[$h];
    }
    public function offsetSet($object, mixed $value): void {
        if (!is_object($object)) throw new TypeError('WeakMap key must be an object');
        $h = spl_object_id($object);
        $this->__o[$h] = $object;
        $this->__d[$h] = $value;
    }
    public function offsetUnset($object): void {
        $h = spl_object_id($object);
        unset($this->__o[$h], $this->__d[$h]);
    }
    public function count(): int { return count($this->__o); }
    public function getIterator(): Iterator {
        foreach ($this->__o as $h => $o) yield $o => $this->__d[$h];
    }
}

final class WeakReference {
    private $__o;
    private function __construct() {}
    public static function create(object $object): WeakReference {
        static $made = [];
        $h = spl_object_id($object);
        if (isset($made[$h]) && $made[$h]->__o === $object) return $made[$h];
        $r = new WeakReference();
        $r->__o = $object;
        return $made[$h] = $r;
    }
    public function get(): ?object { return $this->__o; }
}

class SplFixedArray implements IteratorAggregate, ArrayAccess, Countable, JsonSerializable {
    private $__a = [];
    private $__n = 0;

    public function __construct(int $size = 0) {
        if ($size < 0) throw new ValueError('SplFixedArray::__construct(): Argument #1 ($size) must be greater than or equal to 0');
        $this->__n = $size;
        $this->__a = $size > 0 ? array_fill(0, $size, null) : [];
    }
    private function index($index): int {
        if (is_string($index) && is_numeric($index)) $index = (int) $index;
        if (is_float($index) || is_bool($index)) $index = (int) $index;
        if (!is_int($index)) throw new TypeError('Cannot access offset of type ' . get_debug_type($index) . ' on SplFixedArray');
        if ($index < 0 || $index >= $this->__n) throw new RuntimeException('Index invalid or out of range');
        return $index;
    }
    public function offsetExists($index): bool { return is_numeric($index) && $index >= 0 && $index < $this->__n && $this->__a[(int) $index] !== null; }
    public function offsetGet($index): mixed { return $this->__a[$this->index($index)]; }
    public function offsetSet($index, mixed $value): void {
        if ($index === null) throw new RuntimeException('Index invalid or out of range');
        $this->__a[$this->index($index)] = $value;
    }
    public function offsetUnset($index): void { $this->__a[$this->index($index)] = null; }
    public function count(): int { return $this->__n; }
    public function getSize(): int { return $this->__n; }
    public function setSize(int $size) {
        if ($size < $this->__n) $this->__a = array_slice($this->__a, 0, $size);
        else for ($i = $this->__n; $i < $size; $i++) $this->__a[$i] = null;
        $this->__n = $size;
        return true;
    }
    public function toArray(): array { return $this->__a; }
    public static function fromArray(array $array, bool $preserveKeys = true): SplFixedArray {
        $n = $array ? ($preserveKeys ? max(array_keys($array)) + 1 : count($array)) : 0;
        $f = new SplFixedArray($n);
        $i = 0;
        foreach ($array as $k => $v) {
            if ($preserveKeys) {
                if (!is_int($k) || $k < 0) throw new ValueError('array must contain only positive integer keys');
                $f[$k] = $v;
            } else {
                $f[$i++] = $v;
            }
        }
        return $f;
    }
    public function getIterator(): Iterator { return new ArrayIterator($this->__a); }
    public function jsonSerialize(): array { return $this->__a; }
    public function __wakeup() {}
}

class SplDoublyLinkedList implements Iterator, Countable, ArrayAccess {
    const IT_MODE_LIFO = 2;
    const IT_MODE_FIFO = 0;
    const IT_MODE_DELETE = 1;
    const IT_MODE_KEEP = 0;
    protected $__a = [];
    private $__m = 0;
    private $__i = 0;

    public function push(mixed $value): void { $this->__a[] = $value; }
    public function unshift(mixed $value): void { array_unshift($this->__a, $value); }
    public function pop(): mixed {
        if (!$this->__a) throw new RuntimeException("Can't pop from an empty datastructure");
        return array_pop($this->__a);
    }
    public function shift(): mixed {
        if (!$this->__a) throw new RuntimeException("Can't shift from an empty datastructure");
        return array_shift($this->__a);
    }
    public function top(): mixed {
        if (!$this->__a) throw new RuntimeException("Can't peek at an empty datastructure");
        return $this->__a[count($this->__a) - 1];
    }
    public function bottom(): mixed {
        if (!$this->__a) throw new RuntimeException("Can't peek at an empty datastructure");
        return $this->__a[0];
    }
    public function isEmpty(): bool { return !$this->__a; }
    public function count(): int { return count($this->__a); }
    public function toArray(): array { return $this->__a; }
    public function setIteratorMode(int $mode): int { return $this->__m = $mode; }
    public function getIteratorMode(): int { return $this->__m; }
    public function offsetExists($index): bool { return is_numeric($index) && $index >= 0 && $index < count($this->__a); }
    public function offsetGet($index): mixed {
        if (!$this->offsetExists($index)) throw new OutOfRangeException('SplDoublyLinkedList::offsetGet(): Argument #1 ($index) is out of range');
        return $this->__a[(int) $index];
    }
    public function offsetSet($index, mixed $value): void {
        if ($index === null) { $this->__a[] = $value; return; }
        if (!$this->offsetExists($index)) throw new OutOfRangeException('SplDoublyLinkedList::offsetSet(): Argument #1 ($index) is out of range');
        $this->__a[(int) $index] = $value;
    }
    public function offsetUnset($index): void {
        if (!$this->offsetExists($index)) throw new OutOfRangeException('SplDoublyLinkedList::offsetUnset(): Argument #1 ($index) is out of range');
        array_splice($this->__a, (int) $index, 1);
    }
    public function add(int $index, mixed $value): void {
        if ($index < 0 || $index > count($this->__a)) throw new OutOfRangeException('SplDoublyLinkedList::add(): Argument #1 ($index) is out of range');
        array_splice($this->__a, $index, 0, [$value]);
    }
    private function pos(): int { return $this->__m & self::IT_MODE_LIFO ? count($this->__a) - 1 - $this->__i : $this->__i; }
    public function rewind(): void { $this->__i = 0; }
    public function valid(): bool { return $this->__i >= 0 && $this->__i < count($this->__a); }
    public function current(): mixed { return $this->valid() ? $this->__a[$this->pos()] : null; }
    public function key(): int { return $this->pos(); }
    public function next(): void {
        if ($this->__m & self::IT_MODE_DELETE) {
            if ($this->__m & self::IT_MODE_LIFO) array_pop($this->__a);
            else array_shift($this->__a);
        } else {
            $this->__i++;
        }
    }
    public function prev(): void { $this->__i--; }
    public function __debugInfo() { return ['flags' => $this->__m, 'dllist' => $this->__a]; }
}

class SplQueue extends SplDoublyLinkedList {
    public function enqueue(mixed $value): void { $this->push($value); }
    public function dequeue(): mixed { return $this->shift(); }
}

class SplStack extends SplDoublyLinkedList {
    public function __construct() { $this->setIteratorMode(self::IT_MODE_LIFO); }
}

abstract class SplHeap implements Iterator, Countable {
    private $__a = [];

    abstract protected function compare(mixed $value1, mixed $value2): int;
    public function insert(mixed $value) {
        // the element compare() puts highest first; equal ones after those already in
        $i = count($this->__a);
        while ($i > 0 && $this->compare($value, $this->__a[$i - 1]) > 0) $i--;
        array_splice($this->__a, $i, 0, [$value]);
        return true;
    }
    public function extract(): mixed {
        if (!$this->__a) throw new RuntimeException("Can't extract from an empty heap");
        return array_shift($this->__a);
    }
    public function top(): mixed {
        if (!$this->__a) throw new RuntimeException("Can't peek at an empty heap");
        return $this->__a[0];
    }
    public function isEmpty(): bool { return !$this->__a; }
    public function count(): int { return count($this->__a); }
    public function recoverFromCorruption() { return true; }
    public function isCorrupted(): bool { return false; }
    public function rewind(): void {}
    public function valid(): bool { return (bool) $this->__a; }
    public function current(): mixed { return $this->__a ? $this->__a[0] : null; }
    public function key(): int { return count($this->__a) - 1; }
    public function next(): void { array_shift($this->__a); }
}

class SplMinHeap extends SplHeap {
    protected function compare(mixed $value1, mixed $value2): int { return $value2 <=> $value1; }
}

class SplMaxHeap extends SplHeap {
    protected function compare(mixed $value1, mixed $value2): int { return $value1 <=> $value2; }
}

class SplPriorityQueue implements Iterator, Countable {
    const EXTR_DATA = 1;
    const EXTR_PRIORITY = 2;
    const EXTR_BOTH = 3;
    private $__a = [];
    private $__f = 1;

    public function compare(mixed $priority1, mixed $priority2): int { return $priority1 <=> $priority2; }
    public function insert(mixed $value, mixed $priority) {
        $i = count($this->__a);
        while ($i > 0 && $this->compare($priority, $this->__a[$i - 1][1]) > 0) $i--;
        array_splice($this->__a, $i, 0, [[$value, $priority]]);
        return true;
    }
    private function out(array $e): mixed {
        if ($this->__f == self::EXTR_BOTH) return ['data' => $e[0], 'priority' => $e[1]];
        return $this->__f == self::EXTR_PRIORITY ? $e[1] : $e[0];
    }
    public function setExtractFlags(int $flags): int {
        if (($flags & 3) == 0) throw new RuntimeException('Must specify at least one extract flag');
        return $this->__f = $flags & 3;
    }
    public function getExtractFlags(): int { return $this->__f; }
    public function extract(): mixed {
        if (!$this->__a) throw new RuntimeException("Can't extract from an empty heap");
        return $this->out(array_shift($this->__a));
    }
    public function top(): mixed {
        if (!$this->__a) throw new RuntimeException("Can't peek at an empty heap");
        return $this->out($this->__a[0]);
    }
    public function isEmpty(): bool { return !$this->__a; }
    public function count(): int { return count($this->__a); }
    public function recoverFromCorruption() { return true; }
    public function isCorrupted(): bool { return false; }
    public function rewind(): void {}
    public function valid(): bool { return (bool) $this->__a; }
    public function current(): mixed { return $this->__a ? $this->out($this->__a[0]) : null; }
    public function key(): int { return count($this->__a) - 1; }
    public function next(): void { array_shift($this->__a); }
}

// ---------------------------------------------------------------- iterators

class IteratorIterator implements OuterIterator {
    private $__it;

    public function __construct(Traversable $iterator, ?string $class = null) {
        while ($iterator instanceof IteratorAggregate) $iterator = $iterator->getIterator();
        $this->__it = $iterator;
    }
    public function getInnerIterator(): ?Iterator { return $this->__it; }
    public function rewind(): void { $this->__it->rewind(); }
    public function valid(): bool { return $this->__it->valid(); }
    public function key(): mixed { return $this->__it->key(); }
    public function current(): mixed { return $this->__it->current(); }
    public function next(): void { $this->__it->next(); }
    public function __call($name, $args) { return $this->__it->$name(...$args); }
}

abstract class FilterIterator extends IteratorIterator {
    abstract public function accept(): bool;
    public function __construct(Iterator $iterator) { parent::__construct($iterator); }
    private function fetch(): void {
        $it = $this->getInnerIterator();
        while ($it->valid() && !$this->accept()) $it->next();
    }
    public function rewind(): void {
        parent::rewind();
        $this->fetch();
    }
    public function next(): void {
        parent::next();
        $this->fetch();
    }
}

class CallbackFilterIterator extends FilterIterator {
    private $__cb;
    public function __construct(Iterator $iterator, callable $callback) {
        parent::__construct($iterator);
        $this->__cb = $callback;
    }
    public function accept(): bool {
        $it = $this->getInnerIterator();
        return (bool) ($this->__cb)($it->current(), $it->key(), $it);
    }
}

abstract class RecursiveFilterIterator extends FilterIterator implements RecursiveIterator {
    public function __construct(RecursiveIterator $iterator) { parent::__construct($iterator); }
    public function hasChildren(): bool { return $this->getInnerIterator()->hasChildren(); }
    public function getChildren(): ?RecursiveFilterIterator { return new static($this->getInnerIterator()->getChildren()); }
}

class ParentIterator extends RecursiveFilterIterator {
    public function accept(): bool { return $this->getInnerIterator()->hasChildren(); }
}

class RecursiveCallbackFilterIterator extends CallbackFilterIterator implements RecursiveIterator {
    private $__rcb;
    public function __construct(RecursiveIterator $iterator, callable $callback) {
        parent::__construct($iterator, $callback);
        $this->__rcb = $callback;
    }
    public function hasChildren(): bool { return $this->getInnerIterator()->hasChildren(); }
    public function getChildren(): RecursiveCallbackFilterIterator {
        return new static($this->getInnerIterator()->getChildren(), $this->__rcb);
    }
}

class RecursiveIteratorIterator implements OuterIterator {
    const LEAVES_ONLY = 0;
    const SELF_FIRST = 1;
    const CHILD_FIRST = 2;
    const CATCH_GET_CHILD = 16;
    private $__s = [];   // the iterators, outermost first
    private $__st = [];  // per level: 0 at a fresh element, 1 its element shown before its children, 2 after them
    private $__mode;
    private $__flags;
    private $__max = -1;

    public function __construct(Traversable $iterator, int $mode = self::LEAVES_ONLY, int $flags = 0) {
        while ($iterator instanceof IteratorAggregate) $iterator = $iterator->getIterator();
        if (!$iterator instanceof RecursiveIterator)
            throw new InvalidArgumentException('An instance of RecursiveIterator or IteratorAggregate creating it is required');
        $this->__s = [$iterator];
        $this->__st = [0];
        $this->__mode = $mode;
        $this->__flags = $flags;
    }
    public function rewind(): void {
        $this->__s = [$this->__s[0]];
        $this->__st = [0];
        $this->__s[0]->rewind();
        $this->beginIteration();
        $this->settle();
    }
    private function descend(): bool {
        try {
            $c = $this->callGetChildren();
        } catch (Throwable $e) {
            if (!($this->__flags & self::CATCH_GET_CHILD)) throw $e;
            return false;
        }
        $c->rewind();
        $this->__s[] = $c;
        $this->__st[] = 0;
        $this->beginChildren();
        return true;
    }
    private function settle(): void {
        for (;;) {
            $d = count($this->__s) - 1;
            $it = $this->__s[$d];
            if (!$it->valid()) {
                if ($d == 0) { $this->endIteration(); return; }
                array_pop($this->__s);
                array_pop($this->__st);
                $this->endChildren();
                if ($this->__mode == self::CHILD_FIRST) { $this->__st[$d - 1] = 2; return; }
                $this->__s[$d - 1]->next();
                $this->__st[$d - 1] = 0;
                continue;
            }
            if (($this->__max < 0 || $d < $this->__max) && $this->callHasChildren()) {
                if ($this->__mode == self::SELF_FIRST) { $this->__st[$d] = 1; return; }
                if ($this->descend()) continue;
                $it->next();
                continue;
            }
            return;
        }
    }
    public function next(): void {
        $d = count($this->__s) - 1;
        if ($this->__st[$d] == 1) {
            $this->__st[$d] = 0;
            if (!$this->descend()) $this->__s[$d]->next();
        } else {
            $this->__s[$d]->next();
            $this->__st[$d] = 0;
        }
        $this->settle();
    }
    public function valid(): bool { return $this->__s[count($this->__s) - 1]->valid(); }
    public function key(): mixed { return $this->__s[count($this->__s) - 1]->key(); }
    public function current(): mixed { return $this->__s[count($this->__s) - 1]->current(); }
    public function getDepth(): int { return count($this->__s) - 1; }
    public function getSubIterator(?int $level = null): ?RecursiveIterator {
        if ($level === null) $level = count($this->__s) - 1;
        return $this->__s[$level] ?? null;
    }
    public function getInnerIterator(): RecursiveIterator { return $this->__s[count($this->__s) - 1]; }
    public function beginIteration() {}
    public function endIteration() {}
    public function callHasChildren(): bool { return $this->__s[count($this->__s) - 1]->hasChildren(); }
    public function callGetChildren(): ?RecursiveIterator { return $this->__s[count($this->__s) - 1]->getChildren(); }
    public function beginChildren(): void {}
    public function endChildren(): void {}
    public function nextElement(): void {}
    public function setMaxDepth(int $maxDepth = -1): void {
        if ($maxDepth < -1) throw new OutOfRangeException('RecursiveIteratorIterator::setMaxDepth(): Argument #1 ($maxDepth) must be greater than or equal to -1');
        $this->__max = $maxDepth;
    }
    public function getMaxDepth(): int|false { return $this->__max < 0 ? false : $this->__max; }
    public function __call($name, $args) { return $this->getInnerIterator()->$name(...$args); }
}

class LimitIterator extends IteratorIterator {
    private $__off;
    private $__lim;
    private $__pos = 0;
    public function __construct(Iterator $iterator, int $offset = 0, int $limit = -1) {
        if ($offset < 0) throw new ValueError('LimitIterator::__construct(): Argument #2 ($offset) must be greater than or equal to 0');
        parent::__construct($iterator);
        $this->__off = $offset;
        $this->__lim = $limit;
    }
    public function rewind(): void {
        parent::rewind();
        $this->__pos = 0;
        while ($this->__pos < $this->__off && parent::valid()) { parent::next(); $this->__pos++; }
    }
    public function valid(): bool {
        return ($this->__lim < 0 || $this->__pos < $this->__off + $this->__lim) && parent::valid();
    }
    public function next(): void { parent::next(); $this->__pos++; }
    public function getPosition(): int { return $this->__pos; }
}

class InfiniteIterator extends IteratorIterator {
    public function __construct(Iterator $iterator) { parent::__construct($iterator); }
    public function next(): void {
        parent::next();
        if (!parent::valid()) parent::rewind();
    }
}

class NoRewindIterator extends IteratorIterator {
    private $__started = false;
    public function __construct(Iterator $iterator) { parent::__construct($iterator); }
    public function rewind(): void {}
}

class EmptyIterator implements Iterator {
    public function current(): never { throw new BadMethodCallException('Accessing the value of an EmptyIterator'); }
    public function key(): never { throw new BadMethodCallException('Accessing the key of an EmptyIterator'); }
    public function next(): void {}
    public function rewind(): void {}
    public function valid(): bool { return false; }
}

class AppendIterator extends IteratorIterator {
    private $__its;
    private $__i = 0;
    public function __construct() { $this->__its = new ArrayIterator(); }
    public function append(Iterator $iterator): void {
        $this->__its->append($iterator);
        if (count($this->__its) == 1) { $this->__i = 0; $iterator->rewind(); $this->skip(); }
    }
    private function cur(): ?Iterator { return $this->__its->getArrayCopy()[$this->__i] ?? null; }
    private function skip(): void {
        while (($it = $this->cur()) && !$it->valid()) {
            $this->__i++;
            if ($n = $this->cur()) $n->rewind();
        }
    }
    public function getInnerIterator(): ?Iterator { return $this->cur(); }
    public function getIteratorIndex(): ?int { return $this->cur() ? $this->__i : null; }
    public function getArrayIterator(): ArrayIterator { return $this->__its; }
    public function rewind(): void {
        $this->__i = 0;
        if ($it = $this->cur()) $it->rewind();
        $this->skip();
    }
    public function valid(): bool { return ($it = $this->cur()) !== null && $it->valid(); }
    public function current(): mixed { return ($it = $this->cur()) ? $it->current() : null; }
    public function key(): mixed { return ($it = $this->cur()) ? $it->key() : null; }
    public function next(): void {
        if ($it = $this->cur()) { $it->next(); $this->skip(); }
    }
}

class CachingIterator extends IteratorIterator implements ArrayAccess, Countable, Stringable {
    const CALL_TOSTRING = 1;
    const CATCH_GET_CHILD = 16;
    const TOSTRING_USE_KEY = 2;
    const TOSTRING_USE_CURRENT = 4;
    const TOSTRING_USE_INNER = 8;
    const FULL_CACHE = 256;
    private $__fl;
    private $__has = false;
    private $__k;
    private $__c;
    private $__cache = [];
    public function __construct(Iterator $iterator, int $flags = self::CALL_TOSTRING) {
        parent::__construct($iterator);
        $this->__fl = $flags;
    }
    private function fetch(): void {
        $it = $this->getInnerIterator();
        $this->__has = $it->valid();
        if ($this->__has) {
            $this->__k = $it->key();
            $this->__c = $it->current();
            if ($this->__fl & self::FULL_CACHE) $this->__cache[$this->__k] = $this->__c;
            $it->next();
        }
    }
    public function rewind(): void { parent::rewind(); $this->__cache = []; $this->fetch(); }
    public function valid(): bool { return $this->__has; }
    public function current(): mixed { return $this->__c; }
    public function key(): mixed { return $this->__k; }
    public function next(): void { $this->fetch(); }
    public function hasNext(): bool { return $this->getInnerIterator()->valid(); }
    public function getFlags(): int { return $this->__fl; }
    public function setFlags(int $flags): void { $this->__fl = $flags; }
    public function getCache(): array { return $this->__cache; }
    public function offsetGet($key): mixed { return $this->__cache[$key] ?? null; }
    public function offsetSet($key, mixed $value): void { $this->__cache[$key] = $value; }
    public function offsetExists($key): bool { return isset($this->__cache[$key]); }
    public function offsetUnset($key): void { unset($this->__cache[$key]); }
    public function count(): int { return count($this->__cache); }
    public function __toString(): string {
        if ($this->__fl & self::TOSTRING_USE_KEY) return (string) $this->__k;
        return (string) $this->__c;
    }
}

class RegexIterator extends FilterIterator {
    const USE_KEY = 1;
    const INVERT_MATCH = 2;
    const MATCH = 0;
    const GET_MATCH = 1;
    const ALL_MATCHES = 2;
    const SPLIT = 3;
    const REPLACE = 4;
    public ?string $replacement = null;
    private $__re;
    private $__mode;
    private $__fl;
    private int $__pregFlags;
    protected $__cur;
    public function __construct(Iterator $iterator, string $pattern, int $mode = self::MATCH, int $flags = 0, int $pregFlags = 0) {
        parent::__construct($iterator);
        $this->__re = $pattern;
        $this->__mode = $mode;
        $this->__fl = $flags;
        $this->__pregFlags = $pregFlags;
    }
    public function accept(): bool {
        $it = $this->getInnerIterator();
        $s = (string) ($this->__fl & self::USE_KEY ? $it->key() : $it->current());
        $this->__cur = null;
        switch ($this->__mode) {
            case self::GET_MATCH:
                $r = preg_match($this->__re, $s, $m, $this->__pregFlags) > 0;
                if ($r) $this->__cur = $m;
                break;
            case self::ALL_MATCHES:
                $r = preg_match_all($this->__re, $s, $m, $this->__pregFlags) > 0;
                $this->__cur = $m;
                break;
            case self::SPLIT:
                $m = preg_split($this->__re, $s, -1, $this->__pregFlags);
                $r = $m !== false && count($m) > 1;
                if ($r) $this->__cur = $m;
                break;
            case self::REPLACE:
                $r = preg_match($this->__re, $s) > 0;
                if ($r) $this->__cur = preg_replace($this->__re, (string) $this->replacement, $s);
                break;
            default:
                $r = preg_match($this->__re, $s) > 0;
        }
        if ($this->__fl & self::INVERT_MATCH) return !$r;
        return $r;
    }
    public function current(): mixed { return $this->__cur ?? parent::current(); }
    public function getMode(): int { return $this->__mode; }
    public function setMode(int $mode): void { $this->__mode = $mode; }
    public function getFlags(): int { return $this->__fl; }
    public function setFlags(int $flags): void { $this->__fl = $flags; }
    public function getPregFlags(): int { return $this->__pregFlags; }
    public function setPregFlags(int $pregFlags): void { $this->__pregFlags = $pregFlags; }
    public function getRegex(): string { return $this->__re; }
}

class RecursiveRegexIterator extends RegexIterator implements RecursiveIterator {
    public function __construct(RecursiveIterator $iterator, string $pattern, int $mode = self::MATCH,
                                int $flags = 0, int $pregFlags = 0) {
        parent::__construct($iterator, $pattern, $mode, $flags, $pregFlags);
    }

    public function accept(): bool {
        $inner = $this->getInnerIterator();
        if (!$inner->valid()) return false;
        $value = $inner->current();
        if (is_array($value)) {
            $this->__cur = null;
            return $value !== [];
        }
        return parent::accept();
    }

    public function hasChildren(): bool { return $this->getInnerIterator()->hasChildren(); }

    public function getChildren(): RecursiveRegexIterator {
        return new static($this->getInnerIterator()->getChildren(), $this->getRegex(), $this->getMode(),
                          $this->getFlags(), $this->getPregFlags());
    }
}

class MultipleIterator implements Iterator {
    const MIT_NEED_ANY = 0;
    const MIT_NEED_ALL = 1;
    const MIT_KEYS_NUMERIC = 0;
    const MIT_KEYS_ASSOC = 2;
    private $__its = [];
    private $__fl;
    public function __construct(int $flags = self::MIT_NEED_ALL | self::MIT_KEYS_NUMERIC) { $this->__fl = $flags; }
    public function getFlags(): int { return $this->__fl; }
    public function setFlags(int $flags): void { $this->__fl = $flags; }
    public function attachIterator(Iterator $iterator, string|int|null $info = null): void {
        if ($info === null) $this->__its[] = $iterator;
        else $this->__its[$info] = $iterator;
    }
    public function countIterators(): int { return count($this->__its); }
    public function rewind(): void { foreach ($this->__its as $it) $it->rewind(); }
    public function valid(): bool {
        if (!$this->__its) return false;
        $any = false;
        foreach ($this->__its as $it) {
            if ($it->valid()) $any = true;
            elseif ($this->__fl & self::MIT_NEED_ALL) return false;
        }
        return $any;
    }
    public function next(): void { foreach ($this->__its as $it) $it->next(); }
    public function current(): array {
        $r = [];
        foreach ($this->__its as $k => $it) $r[$k] = $it->valid() ? $it->current() : null;
        return $this->__fl & self::MIT_KEYS_ASSOC ? $r : array_values($r);
    }
    public function key(): array {
        $r = [];
        foreach ($this->__its as $k => $it) $r[$k] = $it->valid() ? $it->key() : null;
        return $this->__fl & self::MIT_KEYS_ASSOC ? $r : array_values($r);
    }
}

// ---------------------------------------------------------------- files

class SplFileInfo implements Stringable {
    private $__p;
    private $__infoClass = null;
    private $__fileClass = null;

    public function __construct(string $filename) { $this->__p = $filename; }
    public function getPathname(): string { return $this->__p; }
    public function getFilename(): string {
        $p = $this->getPathname();
        $i = strrpos($p, '/');
        return $i === false ? $p : substr($p, $i + 1);
    }
    public function getPath(): string {
        $p = $this->getPathname();
        $i = strrpos($p, '/');
        return $i === false ? '' : substr($p, 0, $i);
    }
    public function getExtension(): string {
        $f = $this->getFilename();
        $i = strrpos($f, '.');
        return $i === false ? '' : substr($f, $i + 1);
    }
    public function getBasename(string $suffix = ''): string { return basename($this->getPathname(), $suffix); }
    public function getRealPath(): string|false { return realpath($this->getPathname() === '' ? '.' : $this->getPathname()); }
    public function isDir(): bool { return is_dir($this->getPathname()); }
    public function isFile(): bool { return is_file($this->getPathname()); }
    public function isLink(): bool { return is_link($this->getPathname()); }
    public function isReadable(): bool { return is_readable($this->getPathname()); }
    public function isWritable(): bool { return is_writable($this->getPathname()); }
    public function isExecutable(): bool { return is_executable($this->getPathname()); }
    private function stat_or_fail($v, string $what) {
        if ($v === false) throw new RuntimeException("SplFileInfo::$what(): stat failed for " . $this->getPathname());
        return $v;
    }
    public function getSize(): int|false { return $this->stat_or_fail(@filesize($this->getPathname()), 'getSize'); }
    public function getMTime(): int|false { return $this->stat_or_fail(@filemtime($this->getPathname()), 'getMTime'); }
    public function getATime(): int|false { return $this->stat_or_fail(@filemtime($this->getPathname()), 'getATime'); }
    public function getCTime(): int|false { return $this->stat_or_fail(@filemtime($this->getPathname()), 'getCTime'); }
    public function getPerms(): int|false { return $this->stat_or_fail(@fileperms($this->getPathname()), 'getPerms'); }
    public function getType(): string|false {
        $p = $this->getPathname();
        if (is_link($p)) return 'link';
        if (is_dir($p)) return 'dir';
        if (is_file($p)) return 'file';
        throw new RuntimeException("SplFileInfo::getType(): Lstat failed for $p");
    }
    public function getLinkTarget(): string|false { return $this->getRealPath(); }
    public function getFileInfo(?string $class = null): SplFileInfo {
        $c = $class ?? $this->__infoClass ?? SplFileInfo::class;
        return new $c($this->getPathname());
    }
    public function getPathInfo(?string $class = null): ?SplFileInfo {
        $c = $class ?? $this->__infoClass ?? SplFileInfo::class;
        return new $c($this->getPath());
    }
    public function setInfoClass(string $class = SplFileInfo::class): void { $this->__infoClass = $class; }
    public function setFileClass(string $class = SplFileObject::class): void { $this->__fileClass = $class; }
    public function openFile(string $mode = 'r', bool $useIncludePath = false, $context = null): SplFileObject {
        $c = $this->__fileClass ?? SplFileObject::class;
        return new $c($this->getPathname(), $mode);
    }
    public function __toString(): string { return $this->getPathname(); }
    public function __debugInfo() { return ['pathName' => $this->getPathname(), 'fileName' => $this->getFilename()]; }
}

class DirectoryIterator extends SplFileInfo implements SeekableIterator {
    protected $__dir;
    protected $__ents = [];
    protected $__i = 0;

    public function __construct(string $directory) {
        if ($directory === '') throw new ValueError(static::class . '::__construct(): Argument #1 ($directory) cannot be empty');
        $h = @opendir($directory);
        if ($h === false) throw new UnexpectedValueException(static::class . "::__construct($directory): Failed to open directory: No such file or directory");
        $this->__dir = rtrim($directory, '/');
        if ($this->__dir === '') $this->__dir = '/';
        while (($e = readdir($h)) !== false) $this->__ents[] = $e;
        closedir($h);
        $this->__i = 0;
        $this->skipDots();
    }
    protected function skipDots(): void {}
    public function isDot(): bool {
        $f = $this->__ents[$this->__i] ?? '';
        return $f === '.' || $f === '..';
    }
    public function getFilename(): string { return $this->__ents[$this->__i] ?? ''; }
    public function getPath(): string { return $this->__dir; }
    public function getPathname(): string {
        $f = $this->__ents[$this->__i] ?? '';
        return $f === '' ? '' : ($this->__dir === '/' ? '/' . $f : $this->__dir . '/' . $f);
    }
    public function rewind(): void { $this->__i = 0; $this->skipDots(); }
    public function valid(): bool { return $this->__i < count($this->__ents); }
    public function key(): mixed { return $this->__i; }
    public function current(): mixed { return $this; }
    public function next(): void { $this->__i++; $this->skipDots(); }
    public function seek(int $offset): void { $this->rewind(); for ($k = 0; $k < $offset && $this->valid(); $k++) $this->next(); }
    public function __toString(): string { return $this->getFilename(); }
}

class FilesystemIterator extends DirectoryIterator {
    const CURRENT_MODE_MASK = 240;
    const CURRENT_AS_PATHNAME = 32;
    const CURRENT_AS_FILEINFO = 0;
    const CURRENT_AS_SELF = 16;
    const KEY_MODE_MASK = 3840;
    const KEY_AS_PATHNAME = 0;
    const FOLLOW_SYMLINKS = 16384;
    const KEY_AS_FILENAME = 256;
    const NEW_CURRENT_AND_KEY = 256;
    const OTHER_MODE_MASK = 28672;
    const SKIP_DOTS = 4096;
    const UNIX_PATHS = 8192;
    protected $__fl;

    public function __construct(string $directory, int $flags = FilesystemIterator::KEY_AS_PATHNAME | FilesystemIterator::CURRENT_AS_FILEINFO | FilesystemIterator::SKIP_DOTS) {
        $this->__fl = $flags | self::SKIP_DOTS;
        parent::__construct($directory);
    }
    protected function skipDots(): void {
        if ($this->__fl & self::SKIP_DOTS) while ($this->valid() && $this->isDot()) $this->__i++;
    }
    public function getFlags(): int { return $this->__fl & ~self::SKIP_DOTS | ($this->__fl & self::SKIP_DOTS); }
    public function setFlags(int $flags): void { $this->__fl = $flags; }
    public function key(): mixed { return $this->__fl & self::KEY_AS_FILENAME ? $this->getFilename() : $this->getPathname(); }
    public function current(): mixed {
        if ($this->__fl & self::CURRENT_AS_PATHNAME) return $this->getPathname();
        if ($this->__fl & self::CURRENT_AS_SELF) return $this;
        return $this->getFileInfo();
    }
    public function __toString(): string { return $this->getPathname(); }
}

class RecursiveDirectoryIterator extends FilesystemIterator implements RecursiveIterator {
    private $__sub = '';

    public function __construct(string $directory, int $flags = FilesystemIterator::KEY_AS_PATHNAME | FilesystemIterator::CURRENT_AS_FILEINFO) {
        $this->__fl = $flags;
        DirectoryIterator::__construct($directory);
    }
    public function hasChildren(bool $allowLinks = false): bool {
        if ($this->isDot()) return false;
        $p = $this->getPathname();
        if (!$allowLinks && !($this->__fl & self::FOLLOW_SYMLINKS) && is_link($p)) return false;
        return is_dir($p);
    }
    public function getChildren(): RecursiveDirectoryIterator {
        $c = new static($this->getPathname(), $this->__fl);
        $c->__sub = $this->__sub === '' ? $this->getFilename() : $this->__sub . '/' . $this->getFilename();
        return $c;
    }
    public function getSubPath(): string { return $this->__sub; }
    public function getSubPathname(): string { return $this->__sub === '' ? $this->getFilename() : $this->__sub . '/' . $this->getFilename(); }
}

class GlobIterator extends FilesystemIterator implements Countable {
    public function __construct(string $pattern, int $flags = FilesystemIterator::KEY_AS_PATHNAME | FilesystemIterator::CURRENT_AS_FILEINFO) {
        $this->__fl = $flags;
        $this->__dir = dirname($pattern);
        $this->__ents = array_map('basename', glob($pattern) ?: []);
    }
    public function count(): int { return count($this->__ents); }
}

class SplFileObject extends SplFileInfo implements RecursiveIterator, SeekableIterator {
    const DROP_NEW_LINE = 1;
    const READ_AHEAD = 2;
    const SKIP_EMPTY = 4;
    const READ_CSV = 8;
    private $__h;
    private $__line = false;
    private $__n = 0;
    private $__fl = 0;
    private $__csv = [',', '"', '\\'];

    public function __construct(string $filename, string $mode = 'r', bool $useIncludePath = false, $context = null) {
        parent::__construct($filename);
        $h = @fopen($filename, $mode);
        if ($h === false) throw new RuntimeException("SplFileObject::__construct($filename): Failed to open stream: No such file or directory");
        $this->__h = $h;
    }
    public function fgets(): string {
        $l = fgets($this->__h);
        $this->__n++;
        return $l === false ? '' : $l;
    }
    public function fgetcsv(string $separator = ',', string $enclosure = '"', string $escape = '\\'): array|false {
        return fgetcsv($this->__h, null, $separator, $enclosure, $escape);
    }
    public function fputcsv(array $fields, string $separator = ',', string $enclosure = '"', string $escape = '\\', string $eol = "\n"): int|false {
        return fputcsv($this->__h, $fields, $separator, $enclosure, $escape, $eol);
    }
    public function setCsvControl(string $separator = ',', string $enclosure = '"', string $escape = '\\'): void { $this->__csv = [$separator, $enclosure, $escape]; }
    public function getCsvControl(): array { return $this->__csv; }
    public function fwrite(string $data, int $length = 0): int|false { return $length > 0 ? fwrite($this->__h, $data, $length) : fwrite($this->__h, $data); }
    public function fread(int $length): string|false { return fread($this->__h, $length); }
    public function fgetc(): string|false { return fgetc($this->__h); }
    public function eof(): bool { return feof($this->__h); }
    public function fflush(): bool { return fflush($this->__h); }
    public function ftell(): int|false { return ftell($this->__h); }
    public function fseek(int $offset, int $whence = SEEK_SET): int { return fseek($this->__h, $offset, $whence); }
    public function ftruncate(int $size): bool { return ftruncate($this->__h, $size); }
    public function flock(int $operation, &$wouldBlock = null): bool { return flock($this->__h, $operation); }
    public function fstat(): array { return fstat($this->__h); }
    public function setFlags(int $flags): void { $this->__fl = $flags; }
    public function getFlags(): int { return $this->__fl; }
    public function setMaxLineLen(int $maxLength): void {}
    public function getMaxLineLen(): int { return 0; }
    private function readLine() {
        for (;;) {
            if (feof($this->__h)) return false;
            if ($this->__fl & self::READ_CSV) {
                $l = fgetcsv($this->__h, null, $this->__csv[0], $this->__csv[1], $this->__csv[2]);
                if ($l === false) return false;
                if (($this->__fl & self::SKIP_EMPTY) && $l === [null]) continue;
                return $l;
            }
            $l = fgets($this->__h);
            if ($l === false) $l = '';
            if ($this->__fl & self::DROP_NEW_LINE) $l = rtrim($l, "\r\n");
            if (($this->__fl & self::SKIP_EMPTY) && trim($l) === '') { if (feof($this->__h)) return false; continue; }
            return $l;
        }
    }
    public function rewind(): void {
        rewind($this->__h);
        $this->__n = 0;
        $this->__line = $this->readLine();
    }
    public function valid(): bool {
        if ($this->__fl & self::READ_AHEAD) return $this->__line !== false;
        return $this->__line !== false || !feof($this->__h);
    }
    public function current(): string|array|false { return $this->__line === false ? '' : $this->__line; }
    public function key(): int { return $this->__n; }
    public function next(): void { $this->__line = $this->readLine(); $this->__n++; }
    public function seek(int $line): void {
        $this->rewind();
        for ($i = 0; $i < $line && $this->valid(); $i++) $this->next();
    }
    public function hasChildren(): bool { return false; }
    public function getChildren(): ?RecursiveIterator { return null; }
    public function __toString(): string { return (string) $this->current(); }
}

class SplTempFileObject extends SplFileObject {
    public function __construct(int $maxMemory = 2 * 1024 * 1024) {
        parent::__construct('php://memory', 'w+');
    }
}

// ---- sessions' handler interfaces (session_set_save_handler's)
interface SessionHandlerInterface {
    public function close(): bool;
    public function destroy(string $id): bool;
    public function gc(int $max_lifetime): int|false;
    public function open(string $path, string $name): bool;
    public function read(string $id): string|false;
    public function write(string $id, string $data): bool;
}
interface SessionIdInterface {
    public function create_sid(): string;
}
interface SessionUpdateTimestampHandlerInterface {
    public function validateId(string $id): bool;
    public function updateTimestamp(string $id, string $data): bool;
}

// ---- Fiber: suspended callbacks keep their own execution stacks.
final class FiberError extends Error {}
final class Fiber {
    private function __clone() {}
    public function __construct(callable $callback) { __phprt_fiber('init', $this, $callback); }
    public function start(mixed ...$args): mixed { return __phprt_fiber('start', $this, $args); }
    public function resume(mixed $value = null): mixed { return __phprt_fiber('resume', $this, $value); }
    public function throw(Throwable $exception): mixed { return __phprt_fiber('throw', $this, $exception); }
    public function getReturn(): mixed { return __phprt_fiber('return', $this); }
    public function isStarted(): bool { return __phprt_fiber('state', $this) !== 0; }
    public function isRunning(): bool { return __phprt_fiber('state', $this) === 1; }
    public function isSuspended(): bool { return __phprt_fiber('state', $this) === 2; }
    public function isTerminated(): bool { return __phprt_fiber('state', $this) === 3; }
    public static function suspend(mixed $value = null): mixed { return __phprt_fiber('suspend', $value); }
    public static function getCurrent(): ?Fiber { return __phprt_fiber('current'); }
}

// ---- PDO with the sqlite driver (phprt_builtins_sqlite.inc); any other driver is "could not find driver"
class PDOException extends RuntimeException {
    public $errorInfo = null;
    /** @internal an exception whose code is an SQLSTATE (a string, as php's) */
    public static function __phprt_make(string $message, int|string $code, ?array $info): PDOException {
        $e = new PDOException($message);
        $e->code = $code;
        $e->errorInfo = $info;
        return $e;
    }
}
class PDO {
    const PARAM_NULL = 0;
    const PARAM_BOOL = 5;
    const PARAM_INT = 1;
    const PARAM_STR = 2;
    const PARAM_LOB = 3;
    const PARAM_STMT = 4;
    const PARAM_INPUT_OUTPUT = 2147483648;
    const PARAM_STR_NATL = 1073741824;
    const PARAM_STR_CHAR = 536870912;
    const PARAM_EVT_ALLOC = 0;
    const PARAM_EVT_FREE = 1;
    const PARAM_EVT_EXEC_PRE = 2;
    const PARAM_EVT_EXEC_POST = 3;
    const PARAM_EVT_FETCH_PRE = 4;
    const PARAM_EVT_FETCH_POST = 5;
    const PARAM_EVT_NORMALIZE = 6;
    const FETCH_DEFAULT = 0;
    const FETCH_LAZY = 1;
    const FETCH_ASSOC = 2;
    const FETCH_NUM = 3;
    const FETCH_BOTH = 4;
    const FETCH_OBJ = 5;
    const FETCH_BOUND = 6;
    const FETCH_COLUMN = 7;
    const FETCH_CLASS = 8;
    const FETCH_INTO = 9;
    const FETCH_FUNC = 10;
    const FETCH_GROUP = 65536;
    const FETCH_UNIQUE = 196608;
    const FETCH_KEY_PAIR = 12;
    const FETCH_CLASSTYPE = 262144;
    const FETCH_SERIALIZE = 524288;
    const FETCH_PROPS_LATE = 1048576;
    const FETCH_NAMED = 11;
    const ATTR_AUTOCOMMIT = 0;
    const ATTR_PREFETCH = 1;
    const ATTR_TIMEOUT = 2;
    const ATTR_ERRMODE = 3;
    const ATTR_SERVER_VERSION = 4;
    const ATTR_CLIENT_VERSION = 5;
    const ATTR_SERVER_INFO = 6;
    const ATTR_CONNECTION_STATUS = 7;
    const ATTR_CASE = 8;
    const ATTR_CURSOR_NAME = 9;
    const ATTR_CURSOR = 10;
    const ATTR_ORACLE_NULLS = 11;
    const ATTR_PERSISTENT = 12;
    const ATTR_STATEMENT_CLASS = 13;
    const ATTR_FETCH_TABLE_NAMES = 14;
    const ATTR_FETCH_CATALOG_NAMES = 15;
    const ATTR_DRIVER_NAME = 16;
    const ATTR_STRINGIFY_FETCHES = 17;
    const ATTR_MAX_COLUMN_LEN = 18;
    const ATTR_EMULATE_PREPARES = 20;
    const ATTR_DEFAULT_FETCH_MODE = 19;
    const ATTR_DEFAULT_STR_PARAM = 21;
    const ERRMODE_SILENT = 0;
    const ERRMODE_WARNING = 1;
    const ERRMODE_EXCEPTION = 2;
    const CASE_NATURAL = 0;
    const CASE_LOWER = 2;
    const CASE_UPPER = 1;
    const NULL_NATURAL = 0;
    const NULL_EMPTY_STRING = 1;
    const NULL_TO_STRING = 2;
    const ERR_NONE = '00000';
    const FETCH_ORI_NEXT = 0;
    const FETCH_ORI_PRIOR = 1;
    const FETCH_ORI_FIRST = 2;
    const FETCH_ORI_LAST = 3;
    const FETCH_ORI_ABS = 4;
    const FETCH_ORI_REL = 5;
    const CURSOR_FWDONLY = 0;
    const CURSOR_SCROLL = 1;
    const MYSQL_ATTR_USE_BUFFERED_QUERY = 1000;
    const MYSQL_ATTR_LOCAL_INFILE = 1001;
    const MYSQL_ATTR_INIT_COMMAND = 1002;
    const MYSQL_ATTR_COMPRESS = 1003;
    const MYSQL_ATTR_DIRECT_QUERY = 1004;
    const MYSQL_ATTR_FOUND_ROWS = 1005;
    const MYSQL_ATTR_IGNORE_SPACE = 1006;
    const MYSQL_ATTR_SSL_KEY = 1007;
    const MYSQL_ATTR_SSL_CERT = 1008;
    const MYSQL_ATTR_SSL_CA = 1009;
    const MYSQL_ATTR_SSL_CAPATH = 1010;
    const MYSQL_ATTR_SSL_CIPHER = 1011;
    const MYSQL_ATTR_SERVER_PUBLIC_KEY = 1012;
    const MYSQL_ATTR_MULTI_STATEMENTS = 1013;
    const MYSQL_ATTR_SSL_VERIFY_SERVER_CERT = 1014;
    const MYSQL_ATTR_LOCAL_INFILE_DIRECTORY = 1015;
    const PGSQL_ATTR_DISABLE_PREPARES = 1000;
    const PGSQL_TRANSACTION_IDLE = 0;
    const PGSQL_TRANSACTION_ACTIVE = 1;
    const PGSQL_TRANSACTION_INTRANS = 2;
    const PGSQL_TRANSACTION_INERROR = 3;
    const PGSQL_TRANSACTION_UNKNOWN = 4;
    const SQLITE_DETERMINISTIC = 2048;
    const SQLITE_ATTR_OPEN_FLAGS = 1000;
    const SQLITE_OPEN_READONLY = 1;
    const SQLITE_OPEN_READWRITE = 2;
    const SQLITE_OPEN_CREATE = 4;
    const SQLITE_ATTR_READONLY_STATEMENT = 1001;
    const SQLITE_ATTR_EXTENDED_RESULT_CODES = 1002;
    // the state of each connection, by object id (static, so that var_dump shows none of it, as php's)
    private static array $h = [];

    public function __construct(string $dsn, ?string $username = null, ?string $password = null, ?array $options = null) {
        $colon = strpos($dsn, ':');
        if ($colon === false) {
            throw new PDOException('PDO::__construct(): Argument #1 ($dsn) must be a valid data source name');
        }
        $driver = substr($dsn, 0, $colon);
        $path = substr($dsn, $colon + 1);
        if ($driver === 'sqlite') {
            $flags = (int)($options[PDO::SQLITE_ATTR_OPEN_FLAGS] ?? 6); // SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE
            $db = __phprt_pdo('open', $path, $flags);
        } elseif ($driver === 'mysql') {
            $db = __phprt_pdo('mysql_open', self::mysqlOptions($path, $username, $password, $options ?? []));
        } else {
            throw new PDOException('could not find driver');
        }
        if (is_array($db)) {
            $state = $db[2] ?? 'HY000';
            $info = $driver === 'mysql' ? [$state, $db[0], $db[1]] : null;
            throw PDOException::__phprt_make('SQLSTATE[' . $state . '] [' . $db[0] . '] ' . $db[1], $db[0], $info);
        }
        self::$h[spl_object_id($this)] = ['db' => $db, 'driver' => $driver, 'errmode' => PDO::ERRMODE_EXCEPTION, 'case' => PDO::CASE_NATURAL,
            'nulls' => PDO::NULL_NATURAL, 'stringify' => false, 'fetch' => PDO::FETCH_BOTH,
            'err' => ['00000', null, null], 'stclass' => ['PDOStatement'], 'timeout' => 60, 'tx' => false];
        if ($options !== null) {
            foreach ($options as $k => $v) {
                if ($driver !== 'sqlite' || $k !== PDO::SQLITE_ATTR_OPEN_FLAGS) $this->setAttribute($k, $v);
            }
        }
    }

    private static function mysqlOptions(string $dsn, ?string $username, ?string $password, array $options): array {
        if (($options[PDO::ATTR_PERSISTENT] ?? false) || ($options[PDO::ATTR_EMULATE_PREPARES] ?? false) ||
            !($options[PDO::MYSQL_ATTR_USE_BUFFERED_QUERY] ?? true) || ($options[PDO::MYSQL_ATTR_LOCAL_INFILE] ?? false) ||
            isset($options[PDO::MYSQL_ATTR_LOCAL_INFILE_DIRECTORY]) || isset($options[PDO::MYSQL_ATTR_SERVER_PUBLIC_KEY]) ||
            ($options[PDO::MYSQL_ATTR_MULTI_STATEMENTS] ?? false)) {
            throw PDOException::__phprt_make('SQLSTATE[IM001]: Unsupported PDO MySQL option', 'IM001', ['IM001', null, null]);
        }
        $settings = ['host' => 'localhost', 'port' => 3306, 'user' => $username, 'password' => $password];
        // PHP's PDO DSNs use a doubled semicolon for a literal semicolon in a value.
        $parts = [];
        $part = '';
        $length = strlen($dsn);
        for ($i = 0; $i < $length; ++$i) {
            if ($dsn[$i] === ';') {
                if ($i + 1 < $length && $dsn[$i + 1] === ';') {
                    $part .= ';';
                    ++$i;
                } else {
                    $parts[] = $part;
                    $part = '';
                }
            } else {
                $part .= $dsn[$i];
            }
        }
        $parts[] = $part;
        foreach ($parts as $part) {
            if (!str_contains($part, '=')) continue;
            [$key, $value] = explode('=', $part, 2);
            $key = trim($key);
            if (in_array($key, ['host', 'port', 'dbname', 'unix_socket', 'charset'], true)) {
                $settings[$key] = $value;
            }
        }
        foreach ([PDO::ATTR_TIMEOUT => 'timeout', PDO::MYSQL_ATTR_INIT_COMMAND => 'init',
            PDO::MYSQL_ATTR_COMPRESS => 'compress', PDO::MYSQL_ATTR_FOUND_ROWS => 'found_rows',
            PDO::MYSQL_ATTR_IGNORE_SPACE => 'ignore_space', PDO::MYSQL_ATTR_SSL_KEY => 'ssl_key',
            PDO::MYSQL_ATTR_SSL_CERT => 'ssl_cert', PDO::MYSQL_ATTR_SSL_CA => 'ssl_ca',
            PDO::MYSQL_ATTR_SSL_CAPATH => 'ssl_capath', PDO::MYSQL_ATTR_SSL_CIPHER => 'ssl_cipher',
            PDO::MYSQL_ATTR_SSL_VERIFY_SERVER_CERT => 'ssl_verify'] as $key => $name) {
            if (array_key_exists($key, $options)) $settings[$name] = $options[$key];
        }
        return $settings;
    }

    public function __destruct() {
        $id = spl_object_id($this);
        if ((self::$h[$id]['driver'] ?? '') === 'mysql') {
            __phprt_pdo('close', self::$h[$id]['db']);
            unset(self::$h[$id]);
        }
    }

    /** @internal */
    public function __phprt_state(): array { return self::$h[spl_object_id($this)]; }
    /** @internal */
    public function __phprt_set_err(array $info): void { self::$h[spl_object_id($this)]['err'] = $info; }

    /** @internal Raise the last database error according to the connection's error mode. */
    public function __phprt_fail(string $where, ?PDOStatement $stmt = null): void {
        $h = self::$h[spl_object_id($this)];
        $error = __phprt_pdo('error', $h['db']);
        [$code, $msg] = $error;
        $state = $error[2] ?? match ($code) { 19 => '23000', 12 => '42S02', 9 => '01002', 22 => 'HYC00', 18 => '22001', default => 'HY000' };
        $info = $state === 'HY093' ? [$state, null, null] : [$state, $code, $msg];
        self::$h[spl_object_id($this)]['err'] = $info;
        if ($stmt !== null) $stmt->__phprt_set_err($info);
        $text = 'SQLSTATE[' . $state . ']: ' . self::__phprt_state_text($state);
        if ($state !== 'HY093') $text .= ': ' . $code . ' ' . $msg;
        self::__phprt_raise($h['errmode'], $where, $text, $state, $info);
    }

    /** @internal */
    public static function __phprt_state_text(string $state): string {
        return match ($state) {
            '23000' => 'Integrity constraint violation', '42S02' => 'Base table or view not found',
            '22001' => 'String data, right truncated', '01002' => 'Disconnect error',
            'HYC00' => 'Optional feature not implemented', 'HY093' => 'Invalid parameter number',
            '42S22' => 'Column not found', '42000' => 'Syntax error or access violation',
            'IM001' => 'Driver does not support this function', default => 'General error',
        };
    }

    /** @internal */
    public static function __phprt_raise(int $mode, string $where, string $text, string $state, ?array $info): void {
        if ($mode === PDO::ERRMODE_EXCEPTION) throw PDOException::__phprt_make($text, $state, $info);
        if ($mode === PDO::ERRMODE_WARNING) trigger_error($where . '(): ' . $text, E_USER_WARNING);
    }

    private function ok(): void { self::$h[spl_object_id($this)]['err'] = ['00000', null, null]; }

    public function exec(string $statement): int|false {
        $h = self::$h[spl_object_id($this)];
        if (!__phprt_pdo('exec', $h['db'], $statement)
                && !(PDOStatement::__phprt_drain($this, null) && __phprt_pdo('exec', $h['db'], $statement))) {
            $this->__phprt_fail('PDO::exec');
            return false;
        }
        $this->ok();
        return __phprt_pdo('changes', $h['db']);
    }

    public function sqliteCreateFunction(string $function_name, callable $callback, int $num_args = -1, int $flags = 0): bool {
        return __phprt_pdo('function', self::$h[spl_object_id($this)]['db'], $function_name, $callback, $num_args, $flags);
    }

    public function sqliteCreateAggregate(string $name, callable $step, callable $finalize, int $numArgs = -1): bool {
        return __phprt_pdo('aggregate', self::$h[spl_object_id($this)]['db'], $name, $step, $finalize, $numArgs);
    }

    public function sqliteCreateCollation(string $name, callable $callback): bool {
        return __phprt_pdo('collation', self::$h[spl_object_id($this)]['db'], $name, $callback);
    }

    public function prepare(string $query, array $options = []): PDOStatement|false {
        $h = self::$h[spl_object_id($this)];
        $st = __phprt_pdo('prepare', $h['db'], $query);
        if ($st === false) {
            $this->__phprt_fail('PDO::prepare');
            return false;
        }
        $this->ok();
        $class = $h['stclass'][0];
        $stmt = $class === 'PDOStatement' ? new PDOStatement() : __phprt_new_without_ctor($class);
        $stmt->__phprt_init($this, $st, $query);
        if ($class !== 'PDOStatement' && method_exists($stmt, '__construct')) $stmt->__construct(...($h['stclass'][1] ?? []));
        return $stmt;
    }

    public function query(string $query, ?int $fetchMode = null, mixed ...$fetchModeArgs): PDOStatement|false {
        $stmt = $this->prepare($query);
        if ($stmt === false) return false;
        if (!$stmt->execute()) return false;
        if ($fetchMode !== null) $stmt->setFetchMode($fetchMode, ...$fetchModeArgs);
        return $stmt;
    }

    public function lastInsertId(?string $name = null): string|false {
        return (string)__phprt_pdo('last_id', self::$h[spl_object_id($this)]['db']);
    }

    public function beginTransaction(): bool {
        if ($this->inTransaction()) throw PDOException::__phprt_make('There is already an active transaction', 0, null);
        if ($this->exec($this->__phprt_state()['driver'] === 'mysql' ? 'START TRANSACTION' : 'BEGIN') === false) return false;
        return true;
    }

    public function commit(): bool {
        if (!$this->inTransaction()) throw PDOException::__phprt_make('There is no active transaction', 0, null);
        return $this->exec('COMMIT') !== false;
    }

    public function rollBack(): bool {
        if (!$this->inTransaction()) throw PDOException::__phprt_make('There is no active transaction', 0, null);
        return $this->exec('ROLLBACK') !== false;
    }

    public function inTransaction(): bool {
        return !__phprt_pdo('autocommit', self::$h[spl_object_id($this)]['db']);
    }

    public function setAttribute(int $attribute, mixed $value): bool {
        $id = spl_object_id($this);
        if (self::$h[$id]['driver'] === 'mysql') {
            switch ($attribute) {
                case PDO::ATTR_TIMEOUT:
                    // The timeout is a handshake option and was already applied by the constructor.
                    return false;
                case PDO::ATTR_AUTOCOMMIT:
                    $ok = __phprt_pdo('set_autocommit', self::$h[$id]['db'], (bool)$value);
                    if (!$ok) $this->__phprt_fail('PDO::setAttribute');
                    return $ok;
                case PDO::ATTR_EMULATE_PREPARES: case PDO::ATTR_PERSISTENT:
                    return !$value;
                case PDO::MYSQL_ATTR_USE_BUFFERED_QUERY:
                    return (bool)$value;
            }
        }
        switch ($attribute) {
            case PDO::ATTR_ERRMODE:
                if (!in_array($value, [0, 1, 2], true)) throw new ValueError('PDO::setAttribute(): Argument #2 ($value) must be one of PDO::ERRMODE_SILENT, PDO::ERRMODE_WARNING, or PDO::ERRMODE_EXCEPTION');
                self::$h[$id]['errmode'] = $value; return true;
            case PDO::ATTR_CASE: self::$h[$id]['case'] = (int)$value; return true;
            case PDO::ATTR_ORACLE_NULLS: self::$h[$id]['nulls'] = (int)$value; return true;
            case PDO::ATTR_STRINGIFY_FETCHES: self::$h[$id]['stringify'] = (bool)$value; return true;
            case PDO::ATTR_DEFAULT_FETCH_MODE: self::$h[$id]['fetch'] = (int)$value; return true;
            case PDO::ATTR_STATEMENT_CLASS: self::$h[$id]['stclass'] = (array)$value; return true;
            case PDO::ATTR_TIMEOUT:
                self::$h[$id]['timeout'] = (int)$value;
                __phprt_pdo('busy_timeout', self::$h[$id]['db'], (int)$value * 1000);
                return true;
            case PDO::ATTR_EMULATE_PREPARES: case PDO::ATTR_PERSISTENT: case PDO::ATTR_AUTOCOMMIT:
            case PDO::SQLITE_ATTR_EXTENDED_RESULT_CODES: case PDO::ATTR_DEFAULT_STR_PARAM:
                return true;
        }
        return false;
    }

    public function getAttribute(int $attribute): mixed {
        $h = self::$h[spl_object_id($this)];
        switch ($attribute) {
            case PDO::ATTR_DRIVER_NAME: return $h['driver'];
            case PDO::ATTR_SERVER_VERSION: return __phprt_pdo('version', $h['db']);
            case PDO::ATTR_CLIENT_VERSION: return $h['driver'] === 'mysql' ? __phprt_pdo('client_version', $h['db']) : __phprt_pdo('version');
            case PDO::ATTR_EMULATE_PREPARES:
                if ($h['driver'] === 'mysql') return false;
                break;
            case PDO::MYSQL_ATTR_USE_BUFFERED_QUERY:
                if ($h['driver'] === 'mysql') return true;
                break;
            case PDO::ATTR_CONNECTION_STATUS:
                if ($h['driver'] === 'mysql') return __phprt_pdo('connection_status', $h['db']);
                break;
            case PDO::ATTR_AUTOCOMMIT:
                if ($h['driver'] === 'mysql') return __phprt_pdo('autocommit_enabled', $h['db']) ? 1 : 0;
                break;
            case PDO::ATTR_ERRMODE: return $h['errmode'];
            case PDO::ATTR_CASE: return $h['case'];
            case PDO::ATTR_ORACLE_NULLS: return $h['nulls'];
            case PDO::ATTR_STRINGIFY_FETCHES: return $h['stringify'];
            case PDO::ATTR_DEFAULT_FETCH_MODE: return $h['fetch'];
            case PDO::ATTR_PERSISTENT: return false;
            case PDO::ATTR_STATEMENT_CLASS: return $h['stclass'];
        }
        self::__phprt_raise($h['errmode'], 'PDO::getAttribute',
            'SQLSTATE[IM001]: Driver does not support this function: driver does not support that attribute', 'IM001', ['IM001', null, null]);
        return false;
    }

    public function errorCode(): ?string { return self::$h[spl_object_id($this)]['err'][0]; }
    public function errorInfo(): array { return self::$h[spl_object_id($this)]['err']; }

    public function quote(string $string, int $type = PDO::PARAM_STR): string|false {
        $h = $this->__phprt_state();
        if ($h['driver'] === 'mysql') return __phprt_pdo('quote', $h['db'], $string);
        $nul = strpos($string, "\0");
        if ($nul !== false) $string = substr($string, 0, $nul); // sqlite3_mprintf("%Q") reads a C string
        return "'" . str_replace("'", "''", $string) . "'";
    }

    public static function getAvailableDrivers(): array { return ['mysql', 'sqlite']; }
}

class PDOStatement implements IteratorAggregate {
    public string $queryString = '';
    // the state of each statement, by object id (see PDO::$h)
    private static array $s = [];

    /** @internal */
    public function __phprt_init(PDO $pdo, $st, string $query): void {
        $this->queryString = $query;
        $h = $pdo->__phprt_state();
        self::$s[spl_object_id($this)] = ['pdo' => $pdo, 'driver' => $h['driver'], 'st' => $st, 'cols' => null, 'row' => null, 'done' => true,
            'binds' => [], 'refs' => [], 'mode' => [$h['fetch']], 'count' => 0, 'err' => ['00000', null, null],
            'bound' => [], 'buf' => []];
    }

    public function __destruct() {
        $id = spl_object_id($this);
        if ((self::$s[$id]['driver'] ?? '') === 'mysql') {
            __phprt_pdo('finalize', self::$s[$id]['st']);
            unset(self::$s[$id]);
        }
    }

    /**
     * @internal
     * php frees a statement nobody holds any longer, and with it the read it had in progress; here objects live on, so
     * a statement left in the middle of its rows keeps SQLite from committing ("SQL statements in progress") or from
     * changing a table it reads ("database table is locked"). When SQLite answers with one of those, the connection's
     * statements other than EXCEPT that are not done read the rest of their rows into memory (later fetches return
     * them) and are reset; true when there was any, so that the caller tries again.
     */
    public static function __phprt_drain(PDO $pdo, ?PDOStatement $except): bool {
        $h = $pdo->__phprt_state();
        if ($h['driver'] !== 'sqlite') return false;
        [$code] = __phprt_pdo('error', $h['db']);
        if ($code !== 5 && $code !== 6) return false;
        $skip = $except === null ? -1 : spl_object_id($except);
        $any = false;
        foreach (self::$s as $id => $s) {
            if ($id === $skip || $s['done'] || $s['pdo'] !== $pdo) continue;
            $rows = $s['buf'];
            if ($s['row'] !== null) $rows[] = $s['row'];
            while (is_array($row = __phprt_pdo('step', $s['st']))) $rows[] = $row;
            __phprt_pdo('reset', $s['st']);
            self::$s[$id]['row'] = null;
            self::$s[$id]['done'] = true;
            self::$s[$id]['buf'] = $rows;
            $any = true;
        }
        return $any;
    }

    /** @internal */
    public function __phprt_set_err(array $info): void { self::$s[spl_object_id($this)]['err'] = $info; }

    public function bindValue(int|string $param, mixed $value, int $type = PDO::PARAM_STR): bool {
        self::$s[spl_object_id($this)]['binds'][$param] = [$value, $type];
        unset(self::$s[spl_object_id($this)]['refs'][$param]);
        return true;
    }

    public function bindParam(int|string $param, mixed &$var, int $type = PDO::PARAM_STR, int $maxLength = 0, mixed $driverOptions = null): bool {
        $id = spl_object_id($this);
        self::$s[$id]['refs'][$param] = &$var;
        self::$s[$id]['binds'][$param] = [null, $type];
        return true;
    }

    public function bindColumn(int|string $column, mixed &$var, int $type = PDO::PARAM_STR, int $maxLength = 0, mixed $driverOptions = null): bool {
        self::$s[spl_object_id($this)]['bound'][$column] = &$var;
        return true;
    }

    public function execute(?array $params = null): bool {
        $id = spl_object_id($this);
        $s = self::$s[$id];
        $st = $s['st'];
        $pdo = $s['pdo'];
        __phprt_pdo('reset', $st);
        __phprt_pdo('clear', $st);
        if ($params !== null) {
            $pos = 1;
            foreach ($params as $k => $v) {
                $key = is_int($k) ? $pos++ : $k;
                if (!__phprt_pdo('bind', $st, $key, $v, PDO::PARAM_STR)) { $pdo->__phprt_fail('PDOStatement::execute', $this); return false; }
            }
        } else {
            foreach ($s['binds'] as $k => [$v, $type]) {
                if (array_key_exists($k, $s['refs'])) $v = $s['refs'][$k];
                if (!__phprt_pdo('bind', $st, $k, $v, $type)) { $pdo->__phprt_fail('PDOStatement::execute', $this); return false; }
            }
        }
        self::$s[$id]['buf'] = [];
        $row = __phprt_pdo('step', $st);
        if ($row === false && self::__phprt_drain($pdo, $this)) {
            __phprt_pdo('reset', $st);
            $row = __phprt_pdo('step', $st);
        }
        if ($row === false) {
            self::$s[$id]['done'] = true;
            self::$s[$id]['row'] = null;
            __phprt_pdo('reset', $st);
            $pdo->__phprt_fail('PDOStatement::execute', $this);
            return false;
        }
        $cols = __phprt_pdo('columns', $st);
        if ($s['driver'] === 'mysql') {
            // MySQL describes a statement's column names on the first successful execution.
            $cols = $s['cols'] !== null && count($s['cols']) === count($cols)
                ? $s['cols'] : $this->applyColumnCase($cols);
        }
        self::$s[$id]['cols'] = $cols;
        if ($row === null) {
            self::$s[$id]['done'] = true;
            self::$s[$id]['row'] = null;
            self::$s[$id]['count'] = $s['driver'] === 'mysql' ? __phprt_pdo('row_count', $st)
                : (__phprt_pdo('readonly', $st) ? 0 : __phprt_pdo('changes', $pdo->__phprt_state()['db']));
            __phprt_pdo('reset', $st);
        } else {
            self::$s[$id]['done'] = false;
            self::$s[$id]['row'] = $row;
            self::$s[$id]['count'] = $s['driver'] === 'mysql' ? __phprt_pdo('row_count', $st) : 0;
        }
        self::$s[$id]['err'] = ['00000', null, null];
        $pdo->__phprt_set_err(['00000', null, null]);
        return true;
    }

    // the next row as a list, or null
    private function next(): ?array {
        $id = spl_object_id($this);
        $s = self::$s[$id];
        if ($s['row'] !== null) {
            self::$s[$id]['row'] = null;
            $row = $s['row'];
        } elseif ($s['buf']) {
            $row = array_shift(self::$s[$id]['buf']);
        } elseif ($s['done']) {
            return null;
        } else {
            $row = __phprt_pdo('step', $s['st']);
            if ($row === false) {
                self::$s[$id]['done'] = true;
                $s['pdo']->__phprt_fail('PDOStatement::fetch', $this);
                return null;
            }
            if ($row === null) {
                self::$s[$id]['done'] = true;
                __phprt_pdo('reset', $s['st']);
                return null;
            }
        }
        // the connection's attributes: ATTR_ORACLE_NULLS, ATTR_STRINGIFY_FETCHES
        $h = $s['pdo']->__phprt_state();
        if ($h['nulls'] || $h['stringify']) {
            foreach ($row as $i => $v) {
                if ($h['nulls'] === PDO::NULL_EMPTY_STRING && $v === '') $v = null;
                elseif ($h['nulls'] === PDO::NULL_TO_STRING && $v === null) $v = '';
                if ($h['stringify'] && (is_int($v) || is_float($v))) $v = (string)$v;
                $row[$i] = $v;
            }
        }
        foreach ($s['bound'] as $c => $_) {
            $i = is_int($c) ? $c - 1 : array_search($c, $this->names(), true);
            if ($i !== false && array_key_exists($i, $row)) self::$s[$id]['bound'][$c] = $row[$i];
        }
        return $row;
    }

    private function names(): array {
        $s = self::$s[spl_object_id($this)];
        $cols = $s['cols'] ?? __phprt_pdo('columns', $s['st']);
        return $s['driver'] === 'mysql' ? $cols : $this->applyColumnCase($cols);
    }

    private function applyColumnCase(array $cols): array {
        $case = self::$s[spl_object_id($this)]['pdo']->__phprt_state()['case'];
        if ($case === PDO::CASE_LOWER) $cols = array_map('strtolower', $cols);
        elseif ($case === PDO::CASE_UPPER) $cols = array_map('strtoupper', $cols);
        return $cols;
    }

    // ROW in fetch mode MODE (ARG: the column, class or object; CTOR: the constructor's arguments)
    private function shape(array $row, int $mode, mixed $arg = null, ?array $ctor = null): mixed {
        $names = $this->names();
        $flags = $mode & ~0xffff;
        switch ($mode & 0xffff) {
            case PDO::FETCH_ASSOC:
                $out = [];
                foreach ($row as $i => $v) $out[$names[$i]] = $v;
                return $out;
            case PDO::FETCH_NUM:
                return $row;
            case PDO::FETCH_NAMED:
                $out = [];
                foreach ($row as $i => $v) {
                    $n = $names[$i];
                    if (!array_key_exists($n, $out)) $out[$n] = $v;
                    elseif (is_array($out[$n]) && isset($seen[$n])) $out[$n][] = $v;
                    else { $out[$n] = [$out[$n], $v]; $seen[$n] = true; }
                }
                return $out;
            case PDO::FETCH_OBJ:
                $o = new stdClass();
                foreach ($row as $i => $v) $o->{$names[$i]} = $v;
                return $o;
            case PDO::FETCH_COLUMN:
                $c = (int)($arg ?? 0);
                if (!array_key_exists($c, $row)) throw new ValueError('Invalid column index');
                return $row[$c];
            case PDO::FETCH_CLASS:
                $class = $arg ?? 'stdClass';
                if ($flags & PDO::FETCH_CLASSTYPE) { $class = array_shift($row) ?: 'stdClass'; array_shift($names); }
                $o = __phprt_new_without_ctor($class);
                $late = ($flags & PDO::FETCH_PROPS_LATE) !== 0;
                $set = \Closure::bind(function ($names, $row) { foreach ($row as $i => $v) $this->{$names[$i]} = $v; }, $o, $class === 'stdClass' ? null : $class);
                if (!$late) $set($names, $row);
                if (method_exists($o, '__construct')) $o->__construct(...($ctor ?? []));
                if ($late) $set($names, $row);
                return $o;
            case PDO::FETCH_INTO:
                foreach ($row as $i => $v) $arg->{$names[$i]} = $v;
                return $arg;
            case PDO::FETCH_FUNC:
                return $arg(...$row);
            case PDO::FETCH_BOTH:
            case PDO::FETCH_DEFAULT:
            default:
                $out = [];
                foreach ($row as $i => $v) { $out[$names[$i]] = $v; $out[$i] = $v; }
                return $out;
        }
    }

    public function fetch(int $mode = PDO::FETCH_DEFAULT, int $cursorOrientation = PDO::FETCH_ORI_NEXT, int $cursorOffset = 0): mixed {
        $s = self::$s[spl_object_id($this)];
        $row = $this->next();
        if ($row === null) return false;
        if ($mode === PDO::FETCH_DEFAULT) return $this->shape($row, $s['mode'][0], $s['mode'][1] ?? null, $s['mode'][2] ?? null);
        if (($mode & 0xffff) === PDO::FETCH_CLASS) return $this->shape($row, $mode, $s['mode'][1] ?? 'stdClass', $s['mode'][2] ?? null);
        if ($mode === PDO::FETCH_INTO) return $this->shape($row, $mode, $s['mode'][1] ?? null);
        return $this->shape($row, $mode);
    }

    public function fetchObject(?string $class = 'stdClass', array $constructorArgs = []): object|false {
        $row = $this->next();
        if ($row === null) return false;
        return $this->shape($row, PDO::FETCH_CLASS, $class ?? 'stdClass', $constructorArgs);
    }

    public function fetchColumn(int $column = 0): mixed {
        $row = $this->next();
        if ($row === null) return false;
        if (!array_key_exists($column, $row)) throw new ValueError('Invalid column index');
        return $row[$column];
    }

    public function fetchAll(int $mode = PDO::FETCH_DEFAULT, mixed ...$args): array {
        $s = self::$s[spl_object_id($this)];
        if ($mode === PDO::FETCH_DEFAULT) { $mode = $s['mode'][0]; $args = array_slice($s['mode'], 1); }
        $base = $mode & 0xffff;
        $out = [];
        if ($base === PDO::FETCH_KEY_PAIR) {
            while (($row = $this->next()) !== null) {
                if (count($row) !== 2) throw PDOException::__phprt_make('SQLSTATE[HY000]: General error: fetch mode requires the result set to contain exactly 2 columns.', 'HY000', null);
                $out[$row[0]] = $row[1];
            }
            return $out;
        }
        if ($mode & (PDO::FETCH_GROUP | PDO::FETCH_UNIQUE)) {
            $unique = ($mode & PDO::FETCH_UNIQUE) === PDO::FETCH_UNIQUE;
            $inner = $mode & ~(PDO::FETCH_GROUP | PDO::FETCH_UNIQUE);
            if (($inner & 0xffff) === 0) $inner |= PDO::FETCH_BOTH;
            while (($row = $this->next()) !== null) {
                $key = $row[0];
                $rest = array_slice($row, 1);
                $saved = self::$s[spl_object_id($this)]['cols'];
                self::$s[spl_object_id($this)]['cols'] = array_slice($saved ?? __phprt_pdo('columns', $s['st']), 1);
                $v = ($inner & 0xffff) === PDO::FETCH_COLUMN ? ($rest[0] ?? null) : $this->shape($rest, $inner, $args[0] ?? null, $args[1] ?? null);
                self::$s[spl_object_id($this)]['cols'] = $saved;
                if ($unique) $out[$key] = $v; else $out[$key][] = $v;
            }
            return $out;
        }
        while (($row = $this->next()) !== null) {
            $out[] = match ($base) {
                PDO::FETCH_COLUMN => $this->shape($row, $mode, $args[0] ?? 0),
                PDO::FETCH_CLASS => $this->shape($row, $mode, $args[0] ?? 'stdClass', $args[1] ?? null),
                PDO::FETCH_FUNC => $this->shape($row, $mode, $args[0]),
                default => $this->shape($row, $mode),
            };
        }
        return $out;
    }

    public function setFetchMode(int $mode, mixed ...$args): bool {
        self::$s[spl_object_id($this)]['mode'] = [$mode, ...$args];
        return true;
    }

    public function rowCount(): int { return self::$s[spl_object_id($this)]['count']; }

    public function columnCount(): int {
        $s = self::$s[spl_object_id($this)];
        return count($s['cols'] ?? __phprt_pdo('columns', $s['st']));
    }

    public function getColumnMeta(int $column): array|false {
        $s = self::$s[spl_object_id($this)];
        if ($column < 0) {
            throw new ValueError('PDOStatement::getColumnMeta(): Argument #1 ($column) must be greater than or equal to 0');
        }
        if ($s['driver'] === 'mysql') {
            self::$s[spl_object_id($this)]['err'] = ['00000', null, null];
            $meta = __phprt_pdo('column_meta', $s['st'], $column);
            if ($meta !== false) $meta['name'] = $this->names()[$column];
            return $meta;
        }
        $names = __phprt_pdo('columns', $s['st']);
        if ($column >= count($names)) return false;
        $decl = __phprt_pdo('decltypes', $s['st'])[$column];
        $meta = ['native_type' => __phprt_pdo('types', $s['st'])[$column]];
        if ($decl !== null) $meta['sqlite:decl_type'] = $decl;
        return $meta + ['flags' => [], 'name' => $names[$column], 'len' => -1, 'precision' => 0, 'pdo_type' => PDO::PARAM_STR];
    }

    public function closeCursor(): bool {
        $id = spl_object_id($this);
        __phprt_pdo('reset', self::$s[$id]['st']);
        if (self::$s[$id]['driver'] === 'mysql') {
            __phprt_pdo('clear_metadata', self::$s[$id]['st']);
        }
        self::$s[$id]['row'] = null;
        self::$s[$id]['done'] = true;
        self::$s[$id]['buf'] = [];
        return true;
    }

    public function errorCode(): ?string { return self::$s[spl_object_id($this)]['err'][0]; }
    public function errorInfo(): array { return self::$s[spl_object_id($this)]['err']; }

    public function getIterator(): Iterator {
        $rows = [];
        while (($r = $this->fetch()) !== false) $rows[] = $r;
        return new ArrayIterator($rows);
    }

    public function debugDumpParams(): ?bool {
        echo 'SQL: [' . strlen($this->queryString) . '] ' . $this->queryString . "\n";
        echo 'Params:  ' . count(self::$s[spl_object_id($this)]['binds']) . "\n";
        return null;
    }
}
