// rustc: E0506
// nfcxx: error
// diag: loan-conflict
// After the swap, v.r refers to what w.r did.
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
    let mut v = W { r: &mut t, n: 1 };
    std::mem::swap(&mut w, &mut v);
    t.x = 1;
    w.r.x = 2;
    println!("{}", w.n);
}
