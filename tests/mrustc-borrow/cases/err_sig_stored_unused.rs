// rustc: E0506
// nfcxx: error
// diag: loan-conflict
// A value the signature says may be stored is written while the struct is used again.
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
fn main() {
    let mut x = 1;
    let mut y = 2;
    let mut z = 3;
    let mut w = R { r: &x, n: 0 };
    put(&mut w, &y);
    y = 2;
    println!("{}", w.n);
}
