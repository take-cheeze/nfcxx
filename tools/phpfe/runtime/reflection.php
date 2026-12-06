<?php
// The Reflection classes, written in PHP over what the runtime keeps of functions and classes: __phprt_class_info,
// __phprt_fn_info (with the arrays php_lower.cpp's reflect_fn and reflect_class write) and __phprt_new_without_ctor.
// Compiled once like runtime/spl.php and run before the program. Private members are reached through closures bound
// to the class (Closure::bind), as the code of that class would.

class ReflectionException extends Exception {}

interface Reflector extends Stringable {}

/** @internal the helpers of the Reflection classes */
final class __PhprtRefl {
    // php's modifier bits from the runtime's PHPM_* flags
    static function modifiers(int $f): int {
        $m = 0;
        if ($f & 1) $m |= 1;
        if ($f & 2) $m |= 2;
        if ($f & 4) $m |= 4;
        if ($f & 8) $m |= 16;
        if ($f & 16) $m |= 64;
        if ($f & 32) $m |= 32;
        if ($f & 64) $m |= 128;
        if (!($m & 7)) $m |= 1;
        return $m;
    }

    static function value(array $v) {
        if ($v['k'] == 1) return $v['v'];
        if ($v['k'] == 2) {
            $c = $v['dc'];
            if (strpos($c, '::') !== false) return constant($c);
            $alt = explode('|', $c);
            if (count($alt) == 2) return defined($alt[0]) ? constant($alt[0]) : constant($alt[1]);
            return constant($c);
        }
        return null;
    }

    static function attributes(array $list, ?string $name, int $flags, int $target): array {
        $out = [];
        $counts = [];
        foreach ($list as $a) $counts[strtolower($a['name'])] = ($counts[strtolower($a['name'])] ?? 0) + 1;
        foreach ($list as $a) {
            if ($name !== null) {
                $n = ltrim($name, '\\');
                if ($flags & ReflectionAttribute::IS_INSTANCEOF) {
                    if (!(strcasecmp($a['name'], $n) == 0 || (class_exists($a['name']) && is_a($a['name'], $n, true)))) continue;
                } elseif (strcasecmp($a['name'], $n) != 0) {
                    continue;
                }
            }
            $out[] = new ReflectionAttribute($a, $target, $counts[strtolower($a['name'])] > 1);
        }
        return $out;
    }

    static function type(?string $t): ?ReflectionType {
        if ($t === null || $t === '') return null;
        if ($t[0] == '?') return new ReflectionNamedType(substr($t, 1), true);
        if (strpos($t, '|') !== false) {
            $parts = explode('|', $t);
            $lower = array_map('strtolower', $parts);
            if (count($parts) == 2 && in_array('null', $lower)) {
                $other = $parts[$lower[0] == 'null' ? 1 : 0];
                if (strpos($other, '(') === false) return new ReflectionNamedType($other, true);
            }
            return new ReflectionUnionType($parts);
        }
        if (strpos($t, '&') !== false) return new ReflectionIntersectionType(explode('&', trim($t, '()')));
        $l = strtolower($t);
        return new ReflectionNamedType($t, $l == 'mixed' || $l == 'null');
    }

    // the parameters of a builtin or a function from its parameter text ("&$a $b? ...$c?", =DEFAULT after ?)
    static function params_from_text(?string $text): array {
        $out = [];
        if ($text === null) return $out;
        $i = strpos($text, '|');
        if ($i !== false) $text = substr($text, $i + 1);
        foreach (preg_split('/ +/', trim($text), -1, PREG_SPLIT_NO_EMPTY) as $w) {
            $p = ['type' => null, 'ref' => false, 'variadic' => false, 'promoted' => false, 'attrs' => [], 'default' => ['k' => 0]];
            if ($w[0] == '&') { $p['ref'] = true; $w = substr($w, 1); }
            if (substr($w, 0, 3) == '...') { $p['variadic'] = true; $w = substr($w, 3); }
            $d = null;
            $q = strpos($w, '?');
            if ($q !== false) {
                $d = substr($w, $q + 1);
                $w = substr($w, 0, $q);
                $p['default'] = ['k' => 3];
                if ($d !== '' && $d[0] == '=') {
                    $d = substr($d, 1);
                    if ($d == 'N') $p['default'] = ['k' => 1, 'v' => null];
                    elseif ($d == 'T') $p['default'] = ['k' => 1, 'v' => true];
                    elseif ($d == 'F') $p['default'] = ['k' => 1, 'v' => false];
                    elseif ($d == 'a') $p['default'] = ['k' => 1, 'v' => []];
                    elseif ($d !== '' && $d[0] == 'i') $p['default'] = ['k' => 1, 'v' => (int) substr($d, 1)];
                    elseif ($d !== '' && $d[0] == 'd') $p['default'] = ['k' => 1, 'v' => (float) substr($d, 1)];
                    elseif ($d !== '' && $d[0] == 's') $p['default'] = ['k' => 1, 'v' => hex2bin(substr($d, 1))];
                }
            }
            $p['name'] = ltrim($w, '$');
            $out[] = $p;
        }
        return $out;
    }

    static function call_method(?object $obj, string $class, string $name, array $args) {
        if ($obj === null) {
            $f = Closure::bind(static function (array $a) use ($class, $name) { return $class::$name(...$a); }, null, $class);
        } else {
            $f = Closure::bind(function (array $a) use ($name) { return $this->$name(...$a); }, $obj, $class);
        }
        return $f($args);
    }

    static function get_prop(?object $obj, string $class, string $name) {
        if ($obj === null) {
            $f = Closure::bind(static function () use ($class, $name) { return $class::$$name; }, null, $class);
            return $f();
        }
        $f = Closure::bind(function () use ($name) { return $this->$name; }, $obj, $class);
        return $f();
    }

    static function set_prop(?object $obj, string $class, string $name, $value): void {
        if ($obj === null) {
            $f = Closure::bind(static function ($v) use ($class, $name) { $class::$$name = $v; }, null, $class);
        } else {
            $f = Closure::bind(function ($v) use ($name) { $this->$name = $v; }, $obj, $class);
        }
        $f($value);
    }

    static function isset_prop(object $obj, string $class, string $name): bool {
        $f = Closure::bind(function () use ($name) { return array_key_exists($name, (array) get_object_vars($this)) && isset($this->$name) || (array_key_exists($name, get_object_vars($this))); }, $obj, $class);
        return $f();
    }

    static function class_info(string $name): array {
        static $cache = [];
        $k = strtolower(ltrim($name, '\\'));
        if (isset($cache[$k])) return $cache[$k];
        $i = __phprt_class_info($name);
        if ($i === false) throw new ReflectionException('Class "' . ltrim($name, '\\') . '" does not exist', -1);
        return $cache[$k] = $i;
    }
}

abstract class ReflectionType implements Stringable {
    abstract public function allowsNull(): bool;
    abstract public function __toString(): string;
}

class ReflectionNamedType extends ReflectionType {
    private $__n;
    private $__null;
    public function __construct(string $name, bool $nullable) {
        $this->__n = $name;
        $this->__null = $nullable;
    }
    public function getName(): string { return $this->__n; }
    public function allowsNull(): bool { return $this->__null; }
    public function isBuiltin(): bool {
        return in_array(strtolower($this->__n), ['int', 'float', 'string', 'bool', 'array', 'mixed', 'void', 'null', 'callable',
            'iterable', 'object', 'never', 'false', 'true', 'static'], true);
    }
    public function __toString(): string {
        $l = strtolower($this->__n);
        return ($this->__null && $l != 'mixed' && $l != 'null' ? '?' : '') . $this->__n;
    }
}

class ReflectionUnionType extends ReflectionType {
    private $__t;
    public function __construct(array $parts) {
        $this->__t = array_map(fn($p) => $p[0] == '(' ? new ReflectionIntersectionType(explode('&', trim($p, '()'))) : new ReflectionNamedType($p, strtolower($p) == 'null'), $parts);
    }
    public function getTypes(): array { return $this->__t; }
    public function allowsNull(): bool {
        foreach ($this->__t as $t) if ($t instanceof ReflectionNamedType && in_array(strtolower($t->getName()), ['null', 'mixed'])) return true;
        return false;
    }
    public function __toString(): string { return implode('|', array_map(fn($t) => $t instanceof ReflectionIntersectionType ? "($t)" : (string) $t, $this->__t)); }
}

class ReflectionIntersectionType extends ReflectionType {
    private $__t;
    public function __construct(array $parts) { $this->__t = array_map(fn($p) => new ReflectionNamedType($p, false), $parts); }
    public function getTypes(): array { return $this->__t; }
    public function allowsNull(): bool { return false; }
    public function __toString(): string { return implode('&', array_map('strval', $this->__t)); }
}

class ReflectionAttribute implements Reflector {
    const IS_INSTANCEOF = 2;
    private $__a;
    private $__target;
    private $__rep;
    public function __construct(array $a, int $target, bool $repeated) {
        $this->__a = $a;
        $this->__target = $target;
        $this->__rep = $repeated;
    }
    public function getName(): string { return $this->__a['name']; }
    public function getTarget(): int { return $this->__target; }
    public function isRepeated(): bool { return $this->__rep; }
    public function getArguments(): array {
        $out = [];
        foreach ($this->__a['args'] as $x) {
            $v = __PhprtRefl::value($x);
            if ($x['n'] === null) $out[] = $v;
            else $out[$x['n']] = $v;
        }
        return $out;
    }
    public function newInstance(): object {
        $c = $this->__a['name'];
        if (!class_exists($c)) throw new Error('Attribute class "' . $c . '" not found');
        return new $c(...$this->getArguments());
    }
    public function __toString(): string { return 'Attribute [ ' . $this->getName() . " ]\n"; }
}

abstract class ReflectionFunctionAbstract implements Reflector {
    public string $name = '';
    protected $__i;    // __phprt_fn_info's array, or a method's
    protected $__r;    // the Reflection array of user code, or null

    protected function params_raw(): array {
        if ($this->__r) return $this->__r['params'];
        return __PhprtRefl::params_from_text($this->__i['params'] ?? null);
    }
    public function getName(): string { return $this->name; }
    public function getShortName(): string {
        $i = strrpos($this->name, '\\');
        return $i === false ? $this->name : substr($this->name, $i + 1);
    }
    public function getNamespaceName(): string {
        $i = strrpos($this->name, '\\');
        return $i === false ? '' : substr($this->name, 0, $i);
    }
    public function inNamespace(): bool { return strpos($this->name, '\\') !== false; }
    public function getParameters(): array {
        $out = [];
        foreach ($this->params_raw() as $i => $p) $out[] = new ReflectionParameter([$this, $p, $i], 0);
        return $out;
    }
    public function getNumberOfParameters(): int { return count($this->params_raw()); }
    public function getNumberOfRequiredParameters(): int {
        $n = 0;
        foreach ($this->params_raw() as $i => $p) if ($p['default']['k'] == 0 && !$p['variadic']) $n = $i + 1;
        return $n;
    }
    public function hasReturnType(): bool { return ($this->__r['ret'] ?? null) !== null; }
    public function getReturnType(): ?ReflectionType { return __PhprtRefl::type($this->__r['ret'] ?? null); }
    public function hasTentativeReturnType(): bool { return false; }
    public function getTentativeReturnType(): ?ReflectionType { return null; }
    public function returnsReference(): bool { return (bool) ($this->__r['ref'] ?? false); }
    public function isVariadic(): bool {
        foreach ($this->params_raw() as $p) if ($p['variadic']) return true;
        return false;
    }
    public function isGenerator(): bool { return (bool) ($this->__r['gen'] ?? false); }
    public function getDocComment(): string|false { return $this->__r['doc'] ?? false; }
    public function getFileName(): string|false { return $this->__r['file'] ?? false; }
    public function getStartLine(): int|false { return $this->__r['line'] ?? false; }
    public function getEndLine(): int|false { return $this->__r['end'] ?? false; }
    public function isInternal(): bool { return $this->__r === null; }
    public function isUserDefined(): bool { return $this->__r !== null; }
    public function isClosure(): bool { return (bool) ($this->__i['closure'] ?? false); }
    public function isDeprecated(): bool { return false; }
    public function isStatic(): bool { return (bool) ($this->__i['static'] ?? false); }
    public function getClosureThis(): ?object { return $this->__i['this'] ?? null; }
    public function getClosureScopeClass(): ?ReflectionClass {
        $s = $this->__i['scope'] ?? null;
        return $s === null ? null : new ReflectionClass($s);
    }
    public function getClosureCalledClass(): ?ReflectionClass { return $this->getClosureScopeClass(); }
    public function getClosureUsedVariables(): array {
        $names = explode('|', $this->__i['useinfo'] ?? '|')[0];
        $names = $names === '' ? [] : explode(' ', $names);
        $out = [];
        foreach ($names as $k => $n) $out[ltrim($n, '&$')] = $this->__i['uses'][$k] ?? null;
        return $out;
    }
    public function getStaticVariables(): array { return $this->getClosureUsedVariables(); }
    public function getAttributes(?string $name = null, int $flags = 0): array {
        return __PhprtRefl::attributes($this->__r['attrs'] ?? [], $name, $flags, $this instanceof ReflectionMethod ? Attribute::TARGET_METHOD : Attribute::TARGET_FUNCTION);
    }
    public function getExtension(): ?ReflectionExtension { return null; }
    public function getExtensionName(): string|false { return false; }
}

class ReflectionFunction extends ReflectionFunctionAbstract {
    const IS_DEPRECATED = 2048;
    private $__f;

    public function __construct(Closure|string $function) {
        $i = __phprt_fn_info($function);
        if ($i === false) throw new ReflectionException('Function ' . ltrim($function, '\\') . '() does not exist');
        $this->__i = $i;
        $this->__r = $i['refl'];
        $this->__f = $function;
        $this->name = $i['name'] ?? '{closure}';
    }
    public function invoke(mixed ...$args): mixed { return ($this->__f)(...$args); }
    public function invokeArgs(array $args = []): mixed { return ($this->__f)(...$args); }
    public function getClosure(): Closure { return $this->__f instanceof Closure ? $this->__f : Closure::fromCallable($this->__f); }
    public function isAnonymous(): bool { return $this->__f instanceof Closure && str_contains($this->name, '{closure'); }
    public function isDisabled(): bool { return false; }
    public function __toString(): string { return 'Function [ <user> function ' . $this->name . " ] {\n}\n"; }
}

class ReflectionMethod extends ReflectionFunctionAbstract {
    const IS_STATIC = 16;
    const IS_PUBLIC = 1;
    const IS_PROTECTED = 2;
    const IS_PRIVATE = 4;
    const IS_ABSTRACT = 64;
    const IS_FINAL = 32;
    public string $class = '';
    private $__m;

    public function __construct(object|string $objectOrMethod, ?string $method = null) {
        if ($method === null) {
            if (!is_string($objectOrMethod) || strpos($objectOrMethod, '::') === false)
                throw new ReflectionException('ReflectionMethod::__construct(): Argument #1 ($objectOrMethod) must be a valid method name');
            [$objectOrMethod, $method] = explode('::', $objectOrMethod, 2);
        }
        $cls = is_object($objectOrMethod) ? get_class($objectOrMethod) : $objectOrMethod;
        $ci = __PhprtRefl::class_info($cls);
        $m = $ci['methods'][strtolower($method)] ?? null;
        if ($m === null) throw new ReflectionException('Method ' . $ci['name'] . '::' . $method . '() does not exist');
        $this->__m = $m;
        $this->__i = ['static' => (bool) ($m['flags'] & 8), 'params' => $m['params']];
        $this->__r = $m['refl'];
        $this->name = $m['name'];
        $this->class = $m['class'];
    }
    public static function createFromMethodName(string $method): static { return new static($method); }
    public function getModifiers(): int { return __PhprtRefl::modifiers($this->__m['flags']); }
    public function isPublic(): bool { return (bool) ($this->getModifiers() & self::IS_PUBLIC); }
    public function isPrivate(): bool { return (bool) ($this->__m['flags'] & 4); }
    public function isProtected(): bool { return (bool) ($this->__m['flags'] & 2); }
    public function isStatic(): bool { return (bool) ($this->__m['flags'] & 8); }
    public function isAbstract(): bool { return (bool) ($this->__m['flags'] & 16); }
    public function isFinal(): bool { return (bool) ($this->__m['flags'] & 32); }
    public function isConstructor(): bool { return strtolower($this->name) == '__construct'; }
    public function isDestructor(): bool { return strtolower($this->name) == '__destruct'; }
    public function getDeclaringClass(): ReflectionClass { return new ReflectionClass($this->class); }
    public function setAccessible(bool $accessible): void {}
    public function hasPrototype(): bool { return false; }
    public function getPrototype(): ReflectionMethod { throw new ReflectionException('Method ' . $this->class . '::' . $this->name . ' does not have a prototype'); }
    public function invoke(?object $object = null, mixed ...$args): mixed { return $this->invokeArgs($object, $args); }
    public function invokeArgs(?object $object = null, array $args = []): mixed {
        if ($this->isStatic()) return __PhprtRefl::call_method(null, $this->class, $this->name, $args);
        if ($object === null) throw new ReflectionException('Trying to invoke non static method ' . $this->class . '::' . $this->name . '() without an object');
        return __PhprtRefl::call_method($object, $this->class, $this->name, $args);
    }
    public function getClosure(?object $object = null): Closure {
        $name = $this->name;
        if ($this->isStatic()) return Closure::bind(static fn(...$a) => static::$name(...$a), null, $this->class);
        return Closure::bind(function (...$a) use ($name) { return $this->$name(...$a); }, $object, $this->class);
    }
    public function __toString(): string { return 'Method [ <user> public method ' . $this->name . " ] {\n}\n"; }
}

class ReflectionParameter implements Reflector {
    public string $name = '';
    private $__fn;
    private $__p;
    private $__pos;

    public function __construct($function, int|string $param) {
        if (is_array($function) && count($function) == 3 && $function[0] instanceof ReflectionFunctionAbstract) {
            [$this->__fn, $this->__p, $this->__pos] = $function;
        } else {
            $f = is_array($function) ? new ReflectionMethod($function[0], $function[1]) : new ReflectionFunction($function);
            $found = null;
            foreach ($f->getParameters() as $p) if ($p->getPosition() === $param || $p->getName() === $param) $found = $p;
            if (!$found) throw new ReflectionException('The parameter specified by its ' . (is_int($param) ? 'offset' : 'name') . ' could not be found');
            [$this->__fn, $this->__p, $this->__pos] = [$found->__fn, $found->__p, $found->__pos];
        }
        $this->name = $this->__p['name'];
    }
    public function getName(): string { return $this->name; }
    public function getPosition(): int { return $this->__pos; }
    public function getType(): ?ReflectionType {
        $t = __PhprtRefl::type($this->__p['type']);
        // an implicitly nullable type (T $x = null)
        if ($t instanceof ReflectionNamedType && !$t->allowsNull() && $this->__p['default']['k'] == 1 && $this->__p['default']['v'] === null)
            return new ReflectionNamedType($t->getName(), true);
        return $t;
    }
    public function hasType(): bool { return $this->__p['type'] !== null; }
    public function allowsNull(): bool { $t = $this->getType(); return $t === null || $t->allowsNull(); }
    public function isOptional(): bool {
        if ($this->__p['variadic']) return true;
        $params = $this->__fn->getParameters();
        for ($i = $this->__pos; $i < count($params); $i++)
            if (!$params[$i]->isVariadic() && !$params[$i]->hasDefault()) return false;
        return true;
    }
    /** @internal */
    public function hasDefault(): bool { return $this->__p['default']['k'] != 0; }
    public function isDefaultValueAvailable(): bool { return $this->__p['default']['k'] == 1 || $this->__p['default']['k'] == 2; }
    public function getDefaultValue(): mixed {
        if (!$this->isDefaultValueAvailable()) throw new ReflectionException('Internal error: Failed to retrieve the default value');
        return __PhprtRefl::value($this->__p['default']);
    }
    public function isDefaultValueConstant(): bool { return $this->__p['default']['k'] == 2; }
    public function getDefaultValueConstantName(): ?string {
        if ($this->__p['default']['k'] != 2) return null;
        $c = explode('|', $this->__p['default']['dc']);
        return count($c) == 2 && !defined($c[0]) ? $c[1] : $c[0];
    }
    public function isVariadic(): bool { return (bool) $this->__p['variadic']; }
    public function isPassedByReference(): bool { return (bool) $this->__p['ref']; }
    public function canBePassedByValue(): bool { return !$this->__p['ref']; }
    public function isPromoted(): bool { return (bool) $this->__p['promoted']; }
    public function isArray(): bool { $t = $this->__p['type']; return $t !== null && strtolower(ltrim($t, '?')) == 'array'; }
    public function isCallable(): bool { $t = $this->__p['type']; return $t !== null && strtolower(ltrim($t, '?')) == 'callable'; }
    public function getClass(): ?ReflectionClass {
        $t = $this->getType();
        return $t instanceof ReflectionNamedType && !$t->isBuiltin() ? new ReflectionClass($t->getName()) : null;
    }
    public function getDeclaringFunction(): ReflectionFunctionAbstract { return $this->__fn; }
    public function getDeclaringClass(): ?ReflectionClass {
        return $this->__fn instanceof ReflectionMethod ? $this->__fn->getDeclaringClass() : null;
    }
    public function getAttributes(?string $name = null, int $flags = 0): array {
        return __PhprtRefl::attributes($this->__p['attrs'], $name, $flags, Attribute::TARGET_PARAMETER);
    }
    public function __toString(): string {
        return 'Parameter #' . $this->__pos . ' [ <' . ($this->isOptional() ? 'optional' : 'required') . '> ' .
            ($this->__p['type'] !== null ? $this->__p['type'] . ' ' : '') . '$' . $this->name . ' ]';
    }
}

class ReflectionClass implements Reflector {
    const IS_IMPLICIT_ABSTRACT = 16;
    const IS_EXPLICIT_ABSTRACT = 64;
    const IS_FINAL = 32;
    const IS_READONLY = 65536;
    public string $name = '';
    protected $__c;

    public function __construct(object|string $objectOrClass) {
        $this->__c = __PhprtRefl::class_info(is_object($objectOrClass) ? get_class($objectOrClass) : $objectOrClass);
        $this->name = $this->__c['name'];
    }
    private function refl(): ?array { return $this->__c['refl']; }
    public function getName(): string { return $this->name; }
    public function getShortName(): string {
        $i = strrpos($this->name, '\\');
        return $i === false ? $this->name : substr($this->name, $i + 1);
    }
    public function getNamespaceName(): string {
        $i = strrpos($this->name, '\\');
        return $i === false ? '' : substr($this->name, 0, $i);
    }
    public function inNamespace(): bool { return strpos($this->name, '\\') !== false; }
    public function isInterface(): bool { return (bool) ($this->__c['flags'] & 4); }
    public function isTrait(): bool { return (bool) ($this->__c['flags'] & 8); }
    public function isEnum(): bool { return (bool) ($this->__c['flags'] & 16); }
    public function isAbstract(): bool {
        if ($this->__c['flags'] & 5) return true;
        foreach ($this->__c['methods'] as $m) if ($m['flags'] & 16) return true;
        return false;
    }
    public function isFinal(): bool { return (bool) ($this->__c['flags'] & 2); }
    public function isReadOnly(): bool { return (bool) ($this->__c['flags'] & 32); }
    public function isInstantiable(): bool {
        if ($this->__c['flags'] & (1 | 4 | 8 | 16)) return false;
        $ctor = $this->__c['methods']['__construct'] ?? null;
        return $ctor === null || ($ctor['flags'] & 1) || !($ctor['flags'] & 6);
    }
    public function isCloneable(): bool {
        if (!$this->isInstantiable()) return false;
        $c = $this->__c['methods']['__clone'] ?? null;
        return $c === null || !($c['flags'] & 6);
    }
    public function isInternal(): bool { return $this->__c['internal']; }
    public function isUserDefined(): bool { return !$this->__c['internal']; }
    public function isAnonymous(): bool { return str_contains($this->name, '@anonymous'); }
    public function isIterable(): bool { return !$this->isInterface() && !$this->isAbstract() && $this->implementsInterface('Traversable'); }
    public function isIterateable(): bool { return $this->isIterable(); }
    public function getModifiers(): int {
        $m = 0;
        if ($this->__c['flags'] & 1) $m |= self::IS_EXPLICIT_ABSTRACT;
        if ($this->__c['flags'] & 2) $m |= self::IS_FINAL;
        if ($this->__c['flags'] & 32) $m |= self::IS_READONLY;
        return $m;
    }
    public function getParentClass(): ReflectionClass|false {
        return $this->__c['parent'] === null ? false : new ReflectionClass($this->__c['parent']);
    }
    public function getInterfaceNames(): array { return array_values($this->__c['ifaces']); }
    public function getInterfaces(): array {
        $out = [];
        foreach ($this->__c['ifaces'] as $n) $out[$n] = new ReflectionClass($n);
        return $out;
    }
    public function implementsInterface(ReflectionClass|string $interface): bool {
        $n = $interface instanceof ReflectionClass ? $interface->getName() : ltrim($interface, '\\');
        $i = __PhprtRefl::class_info($n);
        if (!($i['flags'] & 4)) throw new ReflectionException($i['name'] . ' is not an interface');
        return isset($this->__c['ifaces'][strtolower($n)]) || strcasecmp($this->name, $n) == 0;
    }
    public function isSubclassOf(ReflectionClass|string $class): bool {
        $n = $class instanceof ReflectionClass ? $class->getName() : ltrim($class, '\\');
        if (strcasecmp($n, $this->name) == 0) return false;
        __PhprtRefl::class_info($n);
        return is_subclass_of($this->name, $n, true) || isset($this->__c['ifaces'][strtolower($n)]);
    }
    public function isInstance(object $object): bool { return $object instanceof $this->name; }
    public function getConstructor(): ?ReflectionMethod {
        return isset($this->__c['methods']['__construct']) ? new ReflectionMethod($this->name, '__construct') : null;
    }
    public function hasMethod(string $name): bool { return isset($this->__c['methods'][strtolower($name)]); }
    public function getMethod(string $name): ReflectionMethod {
        if (!$this->hasMethod($name)) throw new ReflectionException('Method ' . $this->name . '::' . $name . '() does not exist');
        return new ReflectionMethod($this->name, $name);
    }
    public function getMethods(?int $filter = null): array {
        $out = [];
        foreach ($this->__c['methods'] as $m) {
            $r = new ReflectionMethod($this->name, $m['name']);
            if ($filter === null || ($r->getModifiers() & $filter)) $out[] = $r;
        }
        return $out;
    }
    public function hasProperty(string $name): bool { return isset($this->__c['props'][$name]); }
    public function getProperty(string $name): ReflectionProperty { return new ReflectionProperty($this->name, $name); }
    public function getProperties(?int $filter = null): array {
        $out = [];
        foreach ($this->__c['props'] as $n => $p) {
            $r = new ReflectionProperty($this->name, $n);
            if ($filter === null || ($r->getModifiers() & $filter)) $out[] = $r;
        }
        return $out;
    }
    public function getDefaultProperties(): array {
        $out = [];
        foreach ($this->__c['props'] as $n => $p) if ($p['has_default']) $out[$n] = $p['default'];
        return $out;
    }
    public function getStaticProperties(): array {
        $out = [];
        foreach ($this->__c['props'] as $n => $p) if ($p['static']) $out[$n] = __PhprtRefl::get_prop(null, $p['class'], $n);
        return $out;
    }
    public function getStaticPropertyValue(string $name, mixed $default = null): mixed {
        $p = $this->__c['props'][$name] ?? null;
        if ($p === null || !$p['static']) {
            if (func_num_args() > 1) return $default;
            throw new ReflectionException('Property ' . $this->name . '::$' . $name . ' does not exist');
        }
        return __PhprtRefl::get_prop(null, $p['class'], $name);
    }
    public function setStaticPropertyValue(string $name, mixed $value): void {
        $p = $this->__c['props'][$name] ?? null;
        if ($p === null || !$p['static']) throw new ReflectionException('Class ' . $this->name . ' does not have a property named ' . $name);
        __PhprtRefl::set_prop(null, $p['class'], $name, $value);
    }
    public function hasConstant(string $name): bool { return isset($this->__c['consts'][$name]); }
    public function getConstant(string $name): mixed {
        return isset($this->__c['consts'][$name]) ? constant($this->name . '::' . $name) : false;
    }
    public function getConstants(?int $filter = null): array {
        $out = [];
        foreach ($this->__c['consts'] as $n => $c)
            if ($filter === null || (__PhprtRefl::modifiers($c['flags']) & $filter)) $out[$n] = constant($this->name . '::' . $n);
        return $out;
    }
    public function getReflectionConstant(string $name): ReflectionClassConstant|false {
        return isset($this->__c['consts'][$name]) || isset($this->__c['cases'][$name]) ? new ReflectionClassConstant($this->name, $name) : false;
    }
    public function getReflectionConstants(?int $filter = null): array {
        $out = [];
        foreach ($this->__c['consts'] as $n => $c) {
            $r = new ReflectionClassConstant($this->name, $n);
            if ($filter === null || ($r->getModifiers() & $filter)) $out[] = $r;
        }
        return $out;
    }
    public function newInstance(mixed ...$args): object { $c = $this->name; return new $c(...$args); }
    public function newInstanceArgs(array $args = []): ?object { $c = $this->name; return new $c(...$args); }
    public function newInstanceWithoutConstructor(): object { return __phprt_new_without_ctor($this->name); }
    public function newLazyGhost(callable $initializer, int $options = 0): object { throw new Error('Lazy objects are not supported'); }
    public function getDocComment(): string|false { return $this->refl()['doc'] ?? false; }
    public function getFileName(): string|false { return $this->refl()['file'] ?? false; }
    public function getStartLine(): int|false { return $this->refl()['line'] ?? false; }
    public function getEndLine(): int|false { return $this->refl()['end'] ?? false; }
    public function getAttributes(?string $name = null, int $flags = 0): array {
        return __PhprtRefl::attributes($this->refl()['attrs'] ?? [], $name, $flags, Attribute::TARGET_CLASS);
    }
    public function getTraitNames(): array { return $this->refl()['traits'] ?? []; }
    public function getTraits(): array {
        $out = [];
        foreach ($this->getTraitNames() as $t) $out[$t] = new ReflectionClass($t);
        return $out;
    }
    public function getTraitAliases(): array { return []; }
    public function getExtension(): ?ReflectionExtension { return null; }
    public function getExtensionName(): string|false { return false; }
    /** @internal the doc comment and attributes of a property ($name) or a constant */
    public function __member(string $key): array { return $this->refl()['members'][$key] ?? ['doc' => false, 'attrs' => []]; }
    /** @internal */
    public function __info(): array { return $this->__c; }
    public function __toString(): string { return 'Class [ <user> class ' . $this->name . " ] {\n}\n"; }
}

class ReflectionObject extends ReflectionClass {
    public function __construct(object $object) { parent::__construct($object); }
}

class ReflectionEnum extends ReflectionClass {
    public function __construct(object|string $objectOrClass) {
        parent::__construct($objectOrClass);
        if (!$this->isEnum()) throw new ReflectionException('Class "' . $this->name . '" is not an enum');
    }
    public function isBacked(): bool { return is_subclass_of($this->name, 'BackedEnum'); }
    public function getBackingType(): ?ReflectionNamedType {
        if (!$this->isBacked()) return null;
        foreach ($this->__c['cases'] as $c) return new ReflectionNamedType(is_int($c->value) ? 'int' : 'string', false);
        return null;
    }
    public function hasCase(string $name): bool { return isset($this->__c['cases'][$name]); }
    public function getCase(string $name): ReflectionEnumUnitCase {
        if (!$this->hasCase($name)) throw new ReflectionException('Case ' . $this->name . '::' . $name . ' does not exist');
        return $this->isBacked() ? new ReflectionEnumBackedCase($this->name, $name) : new ReflectionEnumUnitCase($this->name, $name);
    }
    public function getCases(): array {
        $out = [];
        foreach ($this->__c['cases'] as $n => $c) $out[] = $this->getCase($n);
        return $out;
    }
}

class ReflectionClassConstant implements Reflector {
    const IS_PUBLIC = 1;
    const IS_PROTECTED = 2;
    const IS_PRIVATE = 4;
    const IS_FINAL = 32;
    public string $name = '';
    public string $class = '';
    private $__f = 1;
    private $__case = false;

    public function __construct(object|string $class, string $constant) {
        $rc = new ReflectionClass($class);
        $i = $rc->__info();
        if (isset($i['cases'][$constant])) $this->__case = true;
        elseif (!isset($i['consts'][$constant])) throw new ReflectionException('Constant ' . $rc->getName() . '::' . $constant . ' does not exist');
        else $this->__f = $i['consts'][$constant]['flags'];
        $this->name = $constant;
        $this->class = $rc->getName();
    }
    public function getName(): string { return $this->name; }
    public function getValue(): mixed { return constant($this->class . '::' . $this->name); }
    public function getDeclaringClass(): ReflectionClass { return new ReflectionClass($this->class); }
    public function getModifiers(): int { return __PhprtRefl::modifiers($this->__f); }
    public function isPublic(): bool { return (bool) ($this->getModifiers() & 1); }
    public function isPrivate(): bool { return (bool) ($this->__f & 4); }
    public function isProtected(): bool { return (bool) ($this->__f & 2); }
    public function isFinal(): bool { return (bool) ($this->__f & 32); }
    public function isEnumCase(): bool { return $this->__case; }
    public function isDeprecated(): bool { return false; }
    public function hasType(): bool { return false; }
    public function getType(): ?ReflectionType { return null; }
    public function getDocComment(): string|false { return (new ReflectionClass($this->class))->__member($this->name)['doc']; }
    public function getAttributes(?string $name = null, int $flags = 0): array {
        return __PhprtRefl::attributes((new ReflectionClass($this->class))->__member($this->name)['attrs'], $name, $flags, Attribute::TARGET_CLASS_CONSTANT);
    }
    public function __toString(): string { return 'Constant [ public ' . $this->name . " ]\n"; }
}

class ReflectionEnumUnitCase extends ReflectionClassConstant {
    public function getEnum(): ReflectionEnum { return new ReflectionEnum($this->class); }
}

class ReflectionEnumBackedCase extends ReflectionEnumUnitCase {
    public function getBackingValue(): int|string { return $this->getValue()->value; }
}

class ReflectionProperty implements Reflector {
    const IS_STATIC = 16;
    const IS_READONLY = 128;
    const IS_PUBLIC = 1;
    const IS_PROTECTED = 2;
    const IS_PRIVATE = 4;
    public string $name = '';
    public string $class = '';
    private $__p;
    private $__dyn = false;

    public function __construct(object|string $class, string $property) {
        $ci = __PhprtRefl::class_info(is_object($class) ? get_class($class) : $class);
        $p = $ci['props'][$property] ?? null;
        if ($p === null) {
            if (is_object($class) && array_key_exists($property, get_object_vars($class))) {
                $p = ['name' => $property, 'flags' => 1, 'type' => null, 'class' => $ci['name'], 'static' => false, 'has_default' => false, 'default' => null];
                $this->__dyn = true;
            } else {
                throw new ReflectionException('Property ' . $ci['name'] . '::$' . $property . ' does not exist');
            }
        }
        $this->__p = $p;
        $this->name = $property;
        $this->class = $p['class'];
    }
    public function getName(): string { return $this->name; }
    public function getValue(?object $object = null): mixed {
        if ($this->__p['static']) return __PhprtRefl::get_prop(null, $this->class, $this->name);
        if ($object === null) throw new TypeError('ReflectionProperty::getValue(): Argument #1 ($object) must be provided for instance properties');
        return __PhprtRefl::get_prop($object, $this->class, $this->name);
    }
    public function setValue(mixed $objectOrValue = null, mixed $value = null): void {
        if ($this->__p['static']) {
            __PhprtRefl::set_prop(null, $this->class, $this->name, func_num_args() >= 2 ? $value : $objectOrValue);
            return;
        }
        __PhprtRefl::set_prop($objectOrValue, $this->class, $this->name, $value);
    }
    public function isInitialized(?object $object = null): bool {
        if ($this->__p['static']) return true;
        $name = $this->name;
        $f = Closure::bind(function () use ($name) {
            foreach ((array) $this as $k => $v) {
                $i = strrpos($k, "\0");
                if (($i === false ? $k : substr($k, $i + 1)) === $name) return true;
            }
            return false;
        }, $object, $this->class);
        return $f();
    }
    public function hasType(): bool { return $this->__p['type'] !== null; }
    public function getType(): ?ReflectionType { return __PhprtRefl::type($this->__p['type']); }
    public function getSettableType(): ?ReflectionType { return $this->getType(); }
    public function hasDefaultValue(): bool { return !$this->__p['static'] && !$this->__dyn && $this->__p['has_default']; }
    public function getDefaultValue(): mixed { return $this->__p['default']; }
    public function getModifiers(): int { return __PhprtRefl::modifiers($this->__p['flags']); }
    public function isPublic(): bool { return (bool) ($this->getModifiers() & 1); }
    public function isPrivate(): bool { return (bool) ($this->__p['flags'] & 4); }
    public function isProtected(): bool { return (bool) ($this->__p['flags'] & 2); }
    public function isStatic(): bool { return (bool) $this->__p['static']; }
    public function isReadOnly(): bool { return (bool) ($this->__p['flags'] & 64); }
    public function isDefault(): bool { return !$this->__dyn; }
    public function isDynamic(): bool { return $this->__dyn; }
    public function isAbstract(): bool { return false; }
    public function isVirtual(): bool { return false; }
    public function isFinal(): bool { return false; }
    public function hasHooks(): bool { return false; }
    public function getHooks(): array { return []; }
    public function isPromoted(): bool {
        $ctor = (new ReflectionClass($this->class))->getConstructor();
        if (!$ctor) return false;
        foreach ($ctor->getParameters() as $p) if ($p->getName() === $this->name && $p->isPromoted()) return true;
        return false;
    }
    public function getDeclaringClass(): ReflectionClass { return new ReflectionClass($this->class); }
    public function getDocComment(): string|false { return (new ReflectionClass($this->class))->__member('$' . $this->name)['doc']; }
    public function getAttributes(?string $name = null, int $flags = 0): array {
        return __PhprtRefl::attributes((new ReflectionClass($this->class))->__member('$' . $this->name)['attrs'], $name, $flags, Attribute::TARGET_PROPERTY);
    }
    public function setAccessible(bool $accessible): void {}
    public function __toString(): string { return 'Property [ public $' . $this->name . " ]\n"; }
}

class ReflectionExtension implements Reflector {
    public string $name = '';
    public function __construct(string $name) { $this->name = $name; }
    public function getName(): string { return $this->name; }
    public function getVersion(): ?string { return PHP_VERSION; }
    public function __toString(): string { return $this->name; }
}

#[Attribute(Attribute::TARGET_CLASS)]
final class Attribute {
    const TARGET_CLASS = 1;
    const TARGET_FUNCTION = 2;
    const TARGET_METHOD = 4;
    const TARGET_PROPERTY = 8;
    const TARGET_CLASS_CONSTANT = 16;
    const TARGET_PARAMETER = 32;
    const TARGET_ALL = 63;
    const IS_REPEATABLE = 64;
    public function __construct(public int $flags = Attribute::TARGET_ALL) {}
}

final class ReflectionReference {
    private function __construct(private string $id) {}
    public static function fromArrayElement(array $array, int|string $key): ?ReflectionReference {
        $id = __phprt_ref_id($array, $key);
        if ($id === false) throw new ReflectionException('Array key not found');
        return $id === null ? null : new ReflectionReference(sha1($id, true));
    }
    public function getId(): string { return $this->id; }
}

#[Attribute(Attribute::TARGET_METHOD)]
final class ReturnTypeWillChange { public function __construct() {} }

#[Attribute(Attribute::TARGET_CLASS)]
final class AllowDynamicProperties { public function __construct() {} }

#[Attribute(Attribute::TARGET_PARAMETER)]
final class SensitiveParameter { public function __construct() {} }

#[Attribute(Attribute::TARGET_METHOD)]
final class Override { public function __construct() {} }

#[Attribute(Attribute::TARGET_METHOD | Attribute::TARGET_FUNCTION | Attribute::TARGET_CLASS_CONSTANT)]
final class Deprecated {
    public function __construct(public ?string $message = null, public ?string $since = null) {}
}
