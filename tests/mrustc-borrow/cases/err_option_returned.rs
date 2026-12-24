// rustc: E0506
// nfcxx: error
// diag: loan-conflict
// The same, with the struct written while the result is live.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct O<'a> {
    r: Option<&'a mut S>,
    n: i32,
}
fn g<'b>(o: &'b mut O) -> Option<&'b mut i32> {
    match &mut o.r {
        Some(p) => Some(&mut p.x),
        None => None,
    }
}

fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut o = O {
        r: Some(&mut s),
        n: 0,
    };
    let q = g(&mut o);
    o.n = 1;
    if let Some(k) = q {
        *k = 3;
    }
}
