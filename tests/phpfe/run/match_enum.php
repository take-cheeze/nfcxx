<?php
// match (strict comparison, several conditions per arm, default, no subject: match(true)) and enums (pure and
// backed, methods, constants, interfaces, cases(), from/tryFrom, in match and as array values).
function kind($v): string {
    return match (true) {
        is_int($v) && $v < 0 => "negative int",
        is_int($v) => "int",
        is_string($v), is_float($v) => "string or float",
        default => gettype($v),
    };
}
foreach ([-3, 4, "x", 1.5, null, [1]] as $v) echo kind($v), "\n";

$code = 404;
echo match ($code) {
    200, 201 => "ok",
    404 => "not found",
    500 => "server error",
}, "\n";
echo match ("1") { 1 => "int one", "1" => "string one" }, "\n";

interface HasLabel { public function label(): string; }

enum Suit: string implements HasLabel {
    case Hearts = 'H';
    case Diamonds = 'D';
    case Clubs = 'C';
    case Spades = 'S';

    const Wild = self::Spades;

    public function color(): string {
        return match ($this) {
            self::Hearts, self::Diamonds => 'Red',
            self::Clubs, self::Spades => 'Black',
        };
    }
    public function label(): string { return ucfirst(strtolower($this->name)); }
    public static function fromChar(string $c): self { return self::from($c); }
}

enum Status {
    case Active;
    case Inactive;
    public function toggle(): Status { return $this === self::Active ? self::Inactive : self::Active; }
}

echo Suit::Hearts->value, " ", Suit::Hearts->name, " ", Suit::Hearts->color(), " ", Suit::Clubs->label(), "\n";
echo Suit::from('D')->name, " ", Suit::tryFrom('X') === null ? "null" : "?", " ", Suit::fromChar('S')->color(), "\n";
echo count(Suit::cases()), " ", implode(",", array_map(fn($c) => $c->value, Suit::cases())), "\n";
echo Suit::Wild->name, "\n";
var_dump(Suit::Hearts === Suit::from('H'), Suit::Hearts == Suit::Spades, Suit::Hearts instanceof HasLabel);
var_dump(Suit::Hearts instanceof UnitEnum, Suit::Hearts instanceof BackedEnum, Status::Active instanceof BackedEnum);
echo Status::Active->toggle()->name, "\n";
var_dump(Status::Inactive);
var_dump(Suit::Clubs);
print_r(Suit::Hearts);
echo "\n";
print_r([Status::Active]);
$byStatus = [Status::Active->name => 1];
echo implode(",", array_keys($byStatus)), "\n";
try {
    Suit::from('Z');
} catch (ValueError $e) {
    echo get_class($e), ": ", $e->getMessage(), "\n";
}
try {
    echo match (99) { 1 => 'a' };
} catch (\UnhandledMatchError $e) {
    echo $e->getMessage(), "\n";
}
try {
    echo match ("str") { 1 => 'a' };
} catch (\UnhandledMatchError $e) {
    echo $e->getMessage(), "\n";
}
$fn = fn(Status $s) => match ($s) { Status::Active => "on", Status::Inactive => "off" };
echo $fn(Status::Inactive), "\n";
var_dump(Status::Active->name);
echo gettype(Suit::Hearts), "\n";
