// rustc: ok
// nfcxx: ok
// A reference to one of two places is passed to a function that overwrites it.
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
fn f(s: &mut S, t: &mut S, k: bool) -> i32 {
    let r = if k { &mut s.x } else { &mut s.y };
    put(r, &mut t.y);
    s.x + t.y
}
fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 1, y: 2 };
    println!("{}", f(&mut s, &mut t, true));
}
