// rustc: E0506
// nfcxx: error
// diag: loan-conflict
// The result lives while a value only its signature ties it to is written.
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
    let w = R { r: &x, n: 0 };
    let p = pick(&w, &y);
    x = 2;
    println!("{}", p);
}
