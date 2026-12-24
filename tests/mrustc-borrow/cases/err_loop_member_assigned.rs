// rustc: E0499
// nfcxx: error
// diag: loan-already-active
// Assigning only the member does not.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct W<'a> {
    r: &'a mut S,
    n: i32,
}
fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 5, y: 6 };
    let mut w = W { r: &mut s, n: 0 };
    for i in 0..3 {
        w.r = &mut t;
        w.r.x = i;
    }
}
