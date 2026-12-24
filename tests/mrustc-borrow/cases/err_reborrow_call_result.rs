// rustc: E0506
// nfcxx: error
// A call's result keeps the whole two-phase reborrow of *s live, so another field cannot be written.
struct S { x: i32, y: i32 }
fn g(s: &mut S) -> &mut i32 { &mut s.x }
fn f(s: &mut S) -> i32 { let a = g(s); s.y = 1; *a = 2; s.x }
fn main() {
let mut s = S { x: 1, y: 2 }; println!("{}", f(&mut s));
}
