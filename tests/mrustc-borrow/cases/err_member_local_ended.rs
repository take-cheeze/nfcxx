// rustc: E0597
// nfcxx: error
// diag: loan-conflict
// A struct referred to a local of a block that has ended, and is used again.
#![allow(warnings)]
struct R<'a> {
    r: &'a i32,
    n: i32,
}
fn main() {
    let mut x = 1;
    let mut y = 2;
    let mut z = 3;
    let mut w = R { r: &x, n: 0 };
    {
        let l = 3;
        w.r = &l;
        w.r = &x;
    }
    println!("{}", w.n);
}
