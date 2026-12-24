// rustc: E0499
// nfcxx: error
// diag: loan-already-active
// A loan of an earlier round of the loop is still held when it is made again.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 5, y: 6 };
    let mut p = &mut s;
    for i in 0..3 {
        let q = &mut t;
        if i > 1 {
            p = q;
        }
    }
    p.x = 2;
}
