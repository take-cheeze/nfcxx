<?php
namespace App\Models;

interface HasName { public function name(): string; }

trait Greets {
    public $greeting = "Hello";
    public function greet() { return $this->greeting . ", " . $this->name() . " from " . self::class . " " . static::class . " " . __TRAIT__; }
    public static function make(...$a) { return new static(...$a); }
}

class User implements HasName {
    use Greets;
    public function __construct(private string $n = "anon") {}
    public function name(): string { return $this->n; }
}

function helper() { return __FUNCTION__ . " " . __NAMESPACE__; }
const LIMIT = 3;

namespace App;

use App\Models\User;
use App\Models\User as Person;
use function App\Models\helper;
use const App\Models\LIMIT;

class Admin extends User {
    public function greet() { return "Admin: " . parent::greet(); }
}

echo (new User("ann"))->greet(), "\n";
echo (new Admin("bob"))->greet(), "\n";
echo Person::make("cy")->greet(), "\n";
echo helper(), " ", LIMIT, "\n";
echo strlen("abc"), " ", \strlen("abcd"), "\n";
echo User::class, " ", Person::class, " ", namespace\Admin::class, "\n";
var_dump(new Admin("d") instanceof Models\HasName);
var_dump(new Admin("d") instanceof \App\Models\User);
echo get_class(new Admin("e")), "\n";
$c = 'App\Models\User';
echo (new $c("f"))->name(), "\n";
try {
    throw new \RuntimeException("rt");
} catch (\Exception $e) {
    echo get_class($e), " ", $e->getMessage(), "\n";
}

trait Counter {
    private static $count = 0;
    public static function inc() { return ++self::$count; }
}
class A { use Counter; }
class B { use Counter; }
A::inc(); A::inc();
echo A::inc(), " ", B::inc(), "\n";

trait Hello { public function say() { return "Hello"; } }
trait World { public function say() { return "World"; } }
class HW {
    use Hello, World {
        Hello::say insteadof World;
        World::say as protected sayWorld;
        Hello::say as shout;
    }
    public function both() { return $this->say() . " " . $this->sayWorld(); }
}
$h = new HW;
echo $h->both(), " ", $h->shout(), "\n";
