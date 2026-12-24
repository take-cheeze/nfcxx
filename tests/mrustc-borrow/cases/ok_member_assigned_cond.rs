// rustc: ok
// nfcxx: ok
// A call may rebind w.r, or leave it: both referents are free once w is no longer used.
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
    w.r.x = 9;
    println!("{}", w.n);
    println!("{}", s.x + t.x);
}
