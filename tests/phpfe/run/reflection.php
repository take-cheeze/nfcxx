<?php
namespace App;

use Attribute;

#[Attribute]
class Inject { public function __construct(public string $id = 'x') {} }

interface Repo {}
/** The service */
#[Inject('svc')]
class Service implements Repo {
    const VERSION = 2;
    protected static int $count = 5;
    /** @var int */
    private int $secret = 42;
    public function __construct(public Repo|null $repo = null, int $n = self::VERSION, string ...$rest) {}
    private function hidden(int $a, $b = [1, 2]): string { return "hidden $a"; }
    public static function make(): static { return new static(); }
    public function &refy(): array { static $x = []; return $x; }
}
class Child extends Service {}

$rc = new \ReflectionClass(Service::class);
echo $rc->getName(), ' ', $rc->getShortName(), ' ', $rc->getNamespaceName(), "\n";
var_dump($rc->isInstantiable(), $rc->isInterface(), $rc->implementsInterface(Repo::class), $rc->getDocComment());
echo implode(',', $rc->getInterfaceNames()), "\n";
$ctor = $rc->getConstructor();
foreach ($ctor->getParameters() as $p) {
    echo $p->getPosition(), ' ', $p->getName(), ' type=', $p->getType() ?? '-', ' opt=', var_export($p->isOptional(), true),
        ' variadic=', var_export($p->isVariadic(), true), ' promoted=', var_export($p->isPromoted(), true);
    if ($p->isDefaultValueAvailable()) echo ' default=', var_export($p->getDefaultValue(), true);
    $t = $p->getType();
    if ($t instanceof \ReflectionNamedType) echo ' builtin=', var_export($t->isBuiltin(), true), ' null=', var_export($t->allowsNull(), true);
    echo "\n";
}
$m = $rc->getMethod('hidden');
var_dump($m->isPrivate(), $m->getNumberOfParameters(), $m->getNumberOfRequiredParameters(), (string) $m->getReturnType());
echo $m->invoke(new Service, 7), "\n";
echo (new \ReflectionMethod(Service::class . '::make'))->isStatic() ? "static\n" : "inst\n";
$prop = $rc->getProperty('secret');
var_dump($prop->getValue(new Service), $prop->getDocComment(), (string) $prop->getType(), $prop->isPrivate());
$o = new Service; $prop->setValue($o, 9); var_dump($prop->getValue($o));
var_dump($rc->getStaticPropertyValue('count'), $rc->getConstant('VERSION'), $rc->getConstants());
foreach ($rc->getAttributes() as $a) { echo $a->getName(), ' '; var_dump($a->getArguments()); echo $a->newInstance()->id, "\n"; }
$cc = new \ReflectionClass(Child::class);
echo $cc->getParentClass()->getName(), ' ', var_export($cc->isSubclassOf(Service::class), true), "\n";
echo implode(',', array_map(fn($m) => $m->getName(), $rc->getMethods())), "\n";
$pn = array_map(fn($p) => $p->getName(), $rc->getProperties()); sort($pn); echo implode(',', $pn), "\n";
$f = new \ReflectionFunction(function (int $x, ?Service $s = null) use ($o) { return $x; });
echo $f->getNumberOfParameters(), ' ', $f->getParameters()[1]->getType(), ' ', $f->isClosure() ? 'closure' : '', "\n";
$sl = new \ReflectionFunction('str_replace');
echo $sl->getNumberOfParameters(), ' ', $sl->getNumberOfRequiredParameters(), ' ', $sl->isInternal() ? 'internal' : 'user', "\n";
$x = $rc->newInstanceWithoutConstructor(); var_dump($x->repo ?? 'unset');
$y = $rc->newInstanceArgs([null, 3]); var_dump($y instanceof Service);
try { new \ReflectionClass('Nope\Missing'); } catch (\ReflectionException $e) { echo $e->getMessage(), "\n"; }
var_dump($rc->getMethod('refy')->returnsReference(), $rc->hasMethod('MAKE'), $rc->hasProperty('nope'));
