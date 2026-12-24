// rustc: E0506
// nfcxx: error
// diag: loan-conflict
// Assigning w.r does not end the old borrow while w is used: its type still has the lifetime.
#![allow(warnings)]
struct S {
    x: i32,
}
struct W<'a> {
    r: &'a mut S,
    n: i32,
}
fn main() {
    let mut s = S { x: 1 };
    let mut t = S { x: 2 };
    let mut w = W { r: &mut s, n: 0 };
    w.r = &mut t;
    s.x = 3;
    w.r.x = 9;
    println!("{}", w.n);
}
