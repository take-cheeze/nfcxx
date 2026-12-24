// rustc: E0499
// nfcxx: error
// diag: loan-already-active
// A second &mut t is made in a loop while w.r may hold the first.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct W<'a> {
    r: &'a mut S,
    n: i32,
}
fn c<'a>(w: &mut W<'a>, t: &'a mut S, k: bool) {
    if k {
        w.r = t;
    }
    w.n += 1;
}

fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 5, y: 6 };
    let mut w = W { r: &mut s, n: 0 };
    for i in 0..2 {
        c(&mut w, &mut t, i > 0);
    }
    println!("{}", w.n);
}
