// rustc: E0506
// nfcxx: error
// diag: loan-conflict
// The call may have made w.r refer to t.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct W<'a> {
    r: &'a mut S,
    n: i32,
}
fn cw<'a>(w: &mut W<'a>, t: &'a mut S) {
    if w.n > 0 {
        w.r = t;
    }
}

fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 5, y: 6 };
    let mut w = W { r: &mut s, n: 0 };
    cw(&mut w, &mut t);
    t.x = 1;
    w.r.x = 9;
    println!("{}", w.n);
}
