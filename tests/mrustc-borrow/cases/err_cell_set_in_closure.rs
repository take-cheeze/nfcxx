// rustc: E0597
// nfcxx: refused
// The same for a captured cell.
#![allow(warnings)]
use std::cell::Cell;
fn main() { let z = 0; let c = Cell::new(&z); { let x = 5; let f = || c.set(&x); f(); } println!("{:?}", c.get()); }
