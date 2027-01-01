// Ordinary constructs, each function's results compared with what mrustc's binary prints. The arguments go through
// `black_box`: mrustc's optimiser folds some calls with constant arguments wrongly.
use std::hint::black_box;

const K: i32 = 7;
struct P { a: i32, b: u8 }
enum E { A(i32), B { x: u8, y: u16 }, C }
fn casts(x: i32) -> i64 { let a = x as u8; let b = x as i8; let c = x as u64; let d = x as i16 as u32; (a as i64) * 1000000 + (b as i64) * 1000 + (c % 97) as i64 + (d % 13) as i64 * 100 }
fn divs(x: i32, y: i32) -> i32 { x / y * 100 + x % y }
fn shifts(x: i32, n: u32) -> i32 { (x << n) ^ (x >> n) ^ (((x as u32) >> n) as i32) }
fn neg(x: i32) -> i32 { let y = -x; !y ^ K }
fn ranges(x: i32) -> i32 { match x { i32::MIN..=-1 => 1, 0 => 2, 1 | 3 | 5 => 3, n if n % 2 == 0 => 4, 7..=9 => 5, _ => 6 } }
fn labels(n: u32) -> u32 { let mut s = 0; let mut i = 0; 'o: loop { i += 1; let mut j = 0; while j < n { j += 1; if j > i { continue 'o; } if i > n { break 'o s; } if j == 3 { break; } s += i * j; } if i > n { break s; } }; s }
fn modp(p: &mut P, k: i32) { p.a += k; p.b = p.b.wrapping_add(k as u8); }
fn structs(k: i32) -> i32 { let mut p = P { a: 1, b: 250 }; modp(&mut p, k); let P { a, b } = p; a * 1000 + b as i32 }
fn mk(k: u8) -> E { match k % 3 { 0 => E::A(-(k as i32)), 1 => E::B { x: k, y: 300 }, _ => E::C } }
fn enums(k: u8) -> i32 { match mk(k) { E::A(v) => v, E::B { x, y } => x as i32 + y as i32, E::C => -1 } }
fn pick<'a>(c: bool, x: &'a mut i32, y: &'a mut i32) -> &'a mut i32 { if c { x } else { y } }
fn refs(c: bool) -> i32 { let mut x = 1; let mut y = 2; *pick(c, &mut x, &mut y) += 10; x * 100 + y }
fn add<T: Copy + std::ops::Add<Output = T>>(a: T, b: T) -> T { a + b }
fn generics(k: i32) -> i32 { add(k, 2) + add(3u8, 4u8) as i32 }
fn opt(k: i32) -> Option<i32> { if k > 0 { Some(k - 1) } else { None } }
fn whilelet(mut k: i32) -> i32 { let mut s = 0; while let Some(n) = opt(k) { s = s * 3 + n; k = n; } s }
fn arr(k: usize) -> u16 { let mut a = [1u16, 2, 3]; a[k] += 9; let b = [k as u16; 4]; a[k] + b[3] }
fn chars(c: u8) -> u32 { let ch = c as char; let mut n = ch as u32; if ch == 'a' || ch >= 'x' { n += 1000; } n }
fn main() {
    println!("{}", casts(black_box(-1)));
    println!("{}", casts(black_box(300)));
    println!("{}", casts(black_box(-129)));
    println!("{}", divs(black_box(-7), black_box(2)));
    println!("{}", divs(black_box(7), black_box(-2)));
    println!("{}", divs(black_box(100), black_box(7)));
    println!("{}", shifts(black_box(-16), black_box(2)));
    println!("{}", shifts(black_box(5), black_box(31)));
    println!("{}", shifts(black_box(i32::MIN), black_box(1)));
    println!("{}", neg(black_box(5)));
    println!("{}", neg(black_box(-100)));
    println!("{}", ranges(black_box(-3)));
    println!("{}", ranges(black_box(0)));
    println!("{}", ranges(black_box(5)));
    println!("{}", ranges(black_box(8)));
    println!("{}", ranges(black_box(9)));
    println!("{}", ranges(black_box(11)));
    println!("{}", labels(black_box(5)));
    println!("{}", structs(black_box(10)));
    println!("{}", structs(black_box(-3)));
    println!("{}", enums(black_box(3)));
    println!("{}", enums(black_box(4)));
    println!("{}", enums(black_box(5)));
    println!("{}", enums(black_box(255)));
    println!("{}", refs(black_box(true)));
    println!("{}", refs(black_box(false)));
    println!("{}", generics(black_box(1)));
    println!("{}", whilelet(black_box(5)));
    println!("{}", arr(black_box(0)));
    println!("{}", arr(black_box(2)));
    println!("{}", chars(black_box(97)));
    println!("{}", chars(black_box(98)));
    println!("{}", chars(black_box(121)));
}
