// rustc: ok
// nfcxx: ok
// A reference assigned inside the loop that reborrows through it.
struct S { x: i32, y: i32 }
fn f(s: &mut S, t: &mut S, k: bool) -> i32 { let mut r = &mut *s; for i in 0..3 { let a = &mut r.x; *a += i; if i == 1 { r = &mut *t; } } r.x }
fn main() {
let mut s = S{x:1,y:2}; let mut t = S{x:3,y:4}; println!("{}", f(&mut s, &mut t, true));
}
