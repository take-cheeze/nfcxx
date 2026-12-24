// rustc: E0499
// nfcxx: error
// diag: argument-overlap
// Both arguments of mem::swap are the same place.
#![allow(warnings)]
use std::mem;
struct S {
    x: i32,
    y: i32,
}

fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 5, y: 6 };
    mem::swap(&mut s, &mut s);
}
