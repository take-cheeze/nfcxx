// rustc: E0499
// nfcxx: error
// diag: argument-overlap
// The other argument may be the same place.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
fn put(p: &mut i32, q: &mut i32) {
    *p = 1;
    *q = 2;
}
fn set(p: &mut i32) {
    *p = 1;
}
fn f(s: &mut S, k: bool) -> i32 {
    let r = if k { &mut s.x } else { &mut s.y };
    put(r, &mut s.y);
    s.x
}
fn main() {
    let mut s = S { x: 1, y: 2 };
    println!("{}", f(&mut s, true));
}
