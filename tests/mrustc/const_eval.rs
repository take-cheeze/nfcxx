// mrustc's evaluation of constant expressions: signed remainder, signed division of 128 bits, named bounds in patterns
const LOW: i32 = -10;
const FIVE: i64 = -5;
const WIDE: i128 = -(1i128 << 64);

fn below(x: i32) -> i32 { match x { i32::MIN..=-1 => 1, 0 => 2, _ => 3 } }
fn named(x: i32) -> i32 { match x { LOW..=10 => 1, _ => 2 } }
fn one(x: i64) -> i32 { match x { FIVE => 1, _ => 2 } }
fn small(x: i8) -> i32 { match x { i8::MIN..=-100 => 1, -99..=i8::MAX => 2 } }

fn main() {
    let a = 7i32;
    let b = -2i32;
    println!("{} {} {} {}", a % b, -a % b, -a % -b, a / b);
    println!("{} {} {} {}", below(-3), below(i32::MIN), below(0), below(5));
    println!("{} {} {}", named(-10), named(-11), named(0));
    println!("{} {}", one(-5), one(5));
    println!("{} {}", small(-128), small(-1));
    let w = WIDE;
    println!("{} {}", w / 4, w % 7);
}
