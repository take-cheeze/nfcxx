// rustc: E0499
// nfcxx: error
// Two reborrows of one field through a reference that a call returned.
struct S { x: i32, y: i32 }
fn g(s: &mut S) -> &mut S { s }
fn f(s: &mut S, k: bool) -> i32 { let r = g(s); let b = &mut r.x; let c = &mut r.x; *b = 1; *c = 2; r.y }
fn main() {
let mut s = S{x:1,y:2}; println!("{}", f(&mut s, true));
}
