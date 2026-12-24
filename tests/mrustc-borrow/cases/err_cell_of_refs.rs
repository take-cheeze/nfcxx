// rustc: E0506
// nfcxx: error
// A Cell of references, and a signature that lets a function store in it.
#![allow(warnings)]
use std::cell::Cell;
struct R<'a> { r: &'a i32, n: i32 }
struct T2<'a, 'b> { a: &'a i32, b: &'b i32 }
struct M<'a> { m: &'a mut i32 }
fn put<'a>(w: &Cell<&'a i32>, t: &'a i32) { }
fn main() {
let mut x = 1; let mut y = 2; let mut z = 3; let w = Cell::new(&x); put(&w, &y); y = 2; println!("{}", w.get());
}
