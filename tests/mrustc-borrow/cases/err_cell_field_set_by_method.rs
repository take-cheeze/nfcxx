// rustc: E0597
// nfcxx: error
// A method stores a reference in a Cell field through &self: the signature's 'a tells the caller.
#![allow(warnings)]
use std::cell::Cell;
struct W<'a> { c: Cell<&'a i32>, k: i32 }
impl<'a> W<'a> { fn put(&self, v: &'a i32) { self.c.set(v); } fn get(&self) -> &'a i32 { self.c.get() } }
fn main() { let z = 0; let w = W { c: Cell::new(&z), k: 1 }; { let y = 7; w.put(&y); } println!("{} {}", w.get(), w.k); }
