// rustc: E0597
// nfcxx: refused
// A generic function has no signature facts, so its store is refused.
#![allow(warnings)]
use std::cell::Cell;
struct W<'a> { c: Cell<&'a i32> }
trait P<'a> { fn put(&self, v: &'a i32); }
impl<'a> P<'a> for W<'a> { fn put(&self, v: &'a i32) { self.c.set(v); } }
fn g<'a, T: P<'a>>(t: &T, v: &'a i32) { t.put(v); }
fn main() { let z = 0; let w = W { c: Cell::new(&z) }; { let y = 7; g(&w, &y); } println!("{}", w.c.get()); }
