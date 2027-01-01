// A slice is an array whose size is its length, and an index into it is checked against that.
struct P { x: u32, y: u32 }
fn get(s: &[u32], i: usize) -> u32 { s[i] }
fn set(s: &mut [u32], i: usize, v: u32) { s[i] = v; }
fn sum(s: &[u32]) -> u32 { let mut t = 0; let mut i = 0; while i < s.len() { t += s[i]; i += 1; } t }
fn run(k: u32) -> u32 { let mut a = [k, 2, 3]; set(&mut a, 1, 10); sum(&a) + get(&a, 2) }
fn relay(s: &mut [u32], v: u32) { set(s, 0, v); s[1] += get(s, 0); }
fn relayed(k: u32) -> u32 { let mut a = [1, k, 3, 4]; relay(&mut a, 5); sum(&a) * 100 + a[1] }
fn rev(s: &mut [u32]) { let n = s.len(); let mut i = 0; while i < n / 2 { let t = s[i]; s[i] = s[n - 1 - i]; s[n - 1 - i] = t; i += 1; } }
fn reversed(k: u32) -> u32 { let mut a = [k, 2, 3, 4, 5]; rev(&mut a); a[0] * 10000 + a[1] * 1000 + a[2] * 100 + a[3] * 10 + a[4] }
fn outside(k: usize) -> u32 { let a = [1, 2]; get(&a, k) }
fn bytes(s: &[u8]) -> u32 { let mut h = 0u32; let mut i = 0; while i < s.len() { h = h * 31 + s[i] as u32; i += 1; } h }
fn hashed(k: u8) -> u32 { let a = [k, 2u8, 3u8]; bytes(&a) }
fn ys(s: &[P]) -> u32 { let mut t = 0; let mut i = 0; while i < s.len() { t += s[i].y * s[i].x; i += 1; } t }
fn records(k: u32) -> u32 { let a = [P { x: k, y: 2 }, P { x: 3, y: 4 }]; ys(&a) }
fn bumpall(s: &mut [P]) { let n = s.len(); let mut i = 0; while i < n { s[i].x += 1; i += 1; } }
fn bumped(k: u32) -> u32 { let mut a = [P { x: k, y: 2 }, P { x: 3, y: 4 }]; bumpall(&mut a); a[0].x * 100 + a[1].x }
fn elem(x: &mut u32) { *x += 7; }
fn inside(k: u32) -> u32 { let mut a = [k, 1]; let s: &mut [u32] = &mut a; elem(&mut s[1]); a[1] }
// A slice of an array that is a field.
struct B { n: u32, a: [u32; 3] }
struct O { pre: u32, b: B }
fn field(k: u32) -> u32 { let b = B { n: 3, a: [k, 1, 2] }; get(&b.a, 0) + b.n }
fn written(k: u32) -> u32 { let mut b = B { n: 3, a: [k, 1, 2] }; set(&mut b.a, 2, 9); get(&b.a, 0) * 1000 + get(&b.a, 2) * 10 + b.n }
fn deep(k: u32) -> u32 { let mut o = O { pre: 1, b: B { n: 2, a: [3, 4, k] } }; set(&mut o.b.a, 1, 8); o.pre * 10000 + o.b.n * 1000 + get(&o.b.a, 1) * 100 + get(&o.b.a, 2) }
fn through(b: &mut B) { set(&mut b.a, 0, b.n + 40); }
fn thru(k: u32) -> u32 { let mut b = B { n: k, a: [0, 1, 2] }; through(&mut b); get(&b.a, 0) * 10 + get(&b.a, 1) }
fn main() {
    println!("{}", run(1));
    println!("{}", relayed(2));
    println!("{}", reversed(9));
    println!("{}", outside(1));
    println!("{}", hashed(1));
    println!("{}", records(5));
    println!("{}", bumped(8));
    println!("{}", inside(3));
    println!("{}", field(7));
    println!("{}", written(5));
    println!("{}", deep(6));
    println!("{}", thru(2));
}
