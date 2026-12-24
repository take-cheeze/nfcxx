// rustc: E0506
// nfcxx: error
// diag: loan-conflict
// The struct returned holds either argument.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct W<'a> {
    r: &'a mut S,
    n: i32,
}
fn mk<'a>(p: &'a mut S, q: &'a mut S) -> W<'a> {
    if p.x > 0 {
        W { r: p, n: 1 }
    } else {
        W { r: q, n: 2 }
    }
}

fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 5, y: 6 };
    let w = mk(&mut s, &mut t);
    t.x = 4;
    w.r.x = 2;
}
