// rustc: E0499
// nfcxx: error
// Two reborrows of one field through a reference assigned on two paths.
struct S { x: i32, y: i32 }
fn f(s: &mut S, t: &mut S, k: bool) -> i32 { let r; if k { r = s; } else { r = t; } let b = &mut r.x; let c = &mut r.x; *b = 1; *c = 2; r.x }
fn main() {
let mut s = S{x:1,y:2}; let mut t = S{x:3,y:4}; println!("{}", f(&mut s, &mut t, true));
}
