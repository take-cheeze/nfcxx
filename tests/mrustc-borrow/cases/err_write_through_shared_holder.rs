// rustc: E0506
// nfcxx: error
// diag: loan-conflict
// A write through a stored `&mut` while the struct that holds it is borrowed.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct W<'a> {
    r: &'a mut S,
    n: i32,
}
struct Q<'a, 'b> {
    w: &'b mut W<'a>,
    k: i32,
}
struct C<'a, 'b> {
    w: &'b W<'a>,
    k: i32,
}
fn f(c: &C) -> i32 {
    c.w.r.x + c.w.n + c.k
}
fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut w = W { r: &mut s, n: 0 };
    let c = C { w: &w, k: 1 };
    w.r.x = 2;
    println!("{}", f(&c));
}
