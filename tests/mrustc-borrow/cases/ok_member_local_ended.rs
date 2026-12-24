// rustc: ok
// nfcxx: ok
// A struct refers to a local of an inner block and is used only there.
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
        println!("{}", w.n);
    }
}
