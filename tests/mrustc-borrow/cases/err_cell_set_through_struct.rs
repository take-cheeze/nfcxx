// rustc: E0597
// nfcxx: refused
// A store through a &Cell held in a struct is in no summary: refused.
#![allow(warnings)]
use std::cell::Cell;
struct H<'a, 'b> { c: &'b Cell<&'a i32>, v: &'a i32 }
fn go(h: H) { h.c.set(h.v); }
fn main() { let z = 0; let c = Cell::new(&z); { let x = 5; go(H { c: &c, v: &x }); } println!("{:?}", c.get()); }
