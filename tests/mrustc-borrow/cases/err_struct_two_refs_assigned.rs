// rustc: E0506
// nfcxx: error
// diag: loan-conflict
// One of the two is assigned by a call.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct T<'a> {
    a: &'a mut S,
    b: &'a mut S,
}
fn st<'a>(w: &mut T<'a>, p: &'a mut S) {
    w.a = p;
}

fn main() {
    let mut u = S { x: 1, y: 2 };
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 5, y: 6 };
    let mut q = T {
        a: &mut s,
        b: &mut t,
    };
    st(&mut q, &mut u);
    u.x = 1;
    q.b.x = 1;
}
