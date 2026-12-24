// rustc: E0506
// nfcxx: error
// diag: loan-conflict
// A shared loan of an earlier round is live at the write.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct R<'a> {
    r: &'a S,
    n: i32,
}
fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 5, y: 6 };
    let mut w = R { r: &s, n: 0 };
    for i in 0..3 {
        t.x = i;
        if i > 0 {
            w.r = &t;
        }
    }
    println!("{}", w.n);
}
