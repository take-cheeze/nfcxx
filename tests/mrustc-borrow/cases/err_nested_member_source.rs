// rustc: E0506
// nfcxx: error
// diag: loan-conflict
// The same, with the object at the end of the chain written while the result is live.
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
fn f<'c>(q: &'c mut Q) -> &'c mut i32 {
    &mut q.w.r.x
}
fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 1, y: 2 };
    let mut w = W { r: &mut s, n: 0 };
    let mut q = Q { w: &mut w, k: 1 };
    let p = f(&mut q);
    s.x = 2;
    *p = 1;
}
