// rustc: E0506
// nfcxx: error
// diag: loan-conflict
// The same, with a referent written while the struct is used.
#![allow(warnings)]
use std::mem;
struct S {
    x: i32,
    y: i32,
}
struct T<'a> {
    a: &'a mut S,
    b: &'a mut S,
}
fn z<'a>(w: &mut T<'a>) {
    mem::swap(&mut w.a, &mut w.b);
}

fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 5, y: 6 };
    let mut q = T {
        a: &mut s,
        b: &mut t,
    };
    z(&mut q);
    t.x = 1;
    q.a.x = 9;
}
