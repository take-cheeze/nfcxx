// rustc: E0597
// nfcxx: error
// diag: inactive-loan
// mem::replace stores a reference to a local that ends first.
#![allow(warnings)]
use std::mem;
struct S {
    x: i32,
    y: i32,
}
struct W<'a> {
    r: &'a mut S,
    n: i32,
}

fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut w = W { r: &mut s, n: 0 };
    {
        let mut t = S { x: 1, y: 2 };
        let o = mem::replace(&mut w.r, &mut t);
        o.x = 1;
    }
    w.r.x = 2;
}
