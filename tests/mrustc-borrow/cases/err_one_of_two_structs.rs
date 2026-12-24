// rustc: E0506
// nfcxx: error
// diag: loan-conflict
// Either struct may hold the new reference.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct W<'a> {
    r: &'a mut S,
    n: i32,
}
fn sw<'a>(w: &mut W<'a>, t: &'a mut S) {
    *w = W { r: t, n: 1 };
}

fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 1, y: 2 };
    let mut u = S { x: 1, y: 2 };
    let mut v = W { r: &mut s, n: 0 };
    let mut w = W { r: &mut t, n: 0 };
    let k = v.n > 0;
    let r = if k { &mut v } else { &mut w };
    sw(r, &mut u);
    u.x = 1;
    w.r.x = 2;
    println!("{}", v.n);
}
