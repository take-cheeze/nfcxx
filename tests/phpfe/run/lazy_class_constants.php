<?php
// A class's constants and defaults are evaluated on first use: they may name classes declared later, or the class
// being declared through its child (symfony's polyfills: class Normalizer extends Polyfill\Normalizer, whose
// constants are \Normalizer's).
class PolyBase {
    public const FORM_D = Stub::FORM_D;
    public const BOTH = self::FORM_D . "/" . Stub::FORM_C;
    public static $map = [Stub::FORM_C => 'c'];
    public $p = [self::FORM_D, Later::X];
}
class Stub extends PolyBase {
    public const FORM_D = 4;
    public const FORM_C = 16;
}
echo PolyBase::FORM_D, " ", Stub::FORM_D, " ", PolyBase::BOTH, "\n";
var_dump(PolyBase::$map);
class Later { const X = 'later'; }
var_dump((new PolyBase)->p);
enum Suit: string {
    case Hearts = 'H';
    const Wild = self::Hearts;
    const Name = Later::X;
}
echo Suit::Hearts->value, " ", Suit::Wild->name, " ", Suit::Name, " ", Suit::from('H')->name, "\n";
interface HasC { const C = Later::X . "!"; }
class Impl implements HasC {}
echo Impl::C, "\n";
// instanceof a class named at run time: an undeclared name is no object's class (and is not autoloaded)
spl_autoload_register(function ($c) { echo "autoload $c\n"; });
$o = new Impl;
foreach (["view", "HasC", "Impl", "PolyBase"] as $t) var_dump($o instanceof $t);
$k = new Impl;
var_dump($o instanceof $k);
