// rustc: ok
// nfcxx: ok
// The signature ties the result to a reference the body does not return.
#![allow(warnings)]
use std::cell::Cell;
struct R<'a> {
    r: &'a i32,
    n: i32,
}
struct T2<'a, 'b> {
    a: &'a i32,
    b: &'b i32,
}
struct M<'a> {
    m: &'a mut i32,
}
fn pick<'a>(w: &R<'a>, o: &'a i32) -> &'a i32 {
    o
}
fn main() {
    let mut x = 1;
    let mut y = 2;
    let mut z = 3;
    let mut w = R { r: &x, n: 0 };
    let p = pick(&w, &y);
    w.n = 3;
    println!("{}", p);
    x = 2;
    y = 3;
}
