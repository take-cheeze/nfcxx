// rustc: E0506
// nfcxx: error
// diag: loan-conflict
// The field set by the call keeps the referent borrowed.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct O<'a> {
    r: Option<&'a mut S>,
    n: i32,
}
fn st<'a>(o: &mut O<'a>, t: &'a mut S) {
    o.r = Some(t);
}

fn main() {
    let mut t = S { x: 1, y: 2 };
    let mut o = O { r: None, n: 0 };
    st(&mut o, &mut t);
    t.x = 3;
    if let Some(p) = o.r {
        p.x = 5;
    }
}
