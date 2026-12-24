// rustc: E0499
// nfcxx: error
// Two reborrows live at once through a reference assigned inside the loop.
struct S { x: i32, y: i32 }
fn f(s: &mut S, t: &mut S, k: bool) -> i32 { let mut r = &mut *s; let mut n = 0; for i in 0..3 { let a = &mut r.x; let b = &mut r.x; *a = i; *b = i; if i == 1 { r = &mut *t; } n += 1; } r.x + n }
fn main() {
let mut s = S{x:1,y:2}; let mut t = S{x:3,y:4}; println!("{}", f(&mut s, &mut t, true));
}
