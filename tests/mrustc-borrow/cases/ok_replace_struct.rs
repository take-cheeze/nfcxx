// rustc: ok
// nfcxx: ok
// mem::replace of a struct that holds a reference returns the old reference.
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
    let mut t = S { x: 5, y: 6 };
    let mut w = W { r: &mut s, n: 0 };
    let o = mem::replace(&mut w, W { r: &mut t, n: 1 });
    o.r.x = 3;
    w.r.x = 4;
    println!("{}", w.n + o.n);
    println!("{}", s.x + t.x);
}
