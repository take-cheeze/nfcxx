// rustc: E0597
// nfcxx: error
// diag: loan-conflict
// A local is passed for a lifetime of the caller.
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
fn put<'a>(w: &mut R<'a>, t: &'a i32) {
    w.n = *t;
}
fn g<'a>(w: &mut R<'a>) {
    let l = 3;
    put(w, &l);
}
fn main() {
    let mut x = 1;
    let mut y = 2;
    let mut z = 3;
    let mut w = R { r: &x, n: 0 };
    g(&mut w);
    println!("{}", w.n);
}
