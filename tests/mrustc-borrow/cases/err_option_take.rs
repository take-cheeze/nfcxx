// rustc: E0506
// nfcxx: error
// diag: loan-conflict
// Option::take moves the reference out: its referent is still borrowed.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct O<'a> {
    r: Option<&'a mut S>,
    n: i32,
}

fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut o = O {
        r: Some(&mut s),
        n: 0,
    };
    let t = o.r.take();
    s.x = 5;
    if let Some(p) = t {
        p.x = 2;
    }
}
