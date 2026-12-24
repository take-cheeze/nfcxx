// rustc: E0506
// nfcxx: error
// clear() on the children leaves the reference of the parent.
#![allow(warnings)]
struct Tr<'a> { v: &'a i32, k: Vec<Tr<'a>> }
fn main() { let mut y = 1; let x = 2; let mut t = Tr { v: &y, k: vec![Tr { v: &x, k: Vec::new() }] }; t.k.clear(); y = 2; println!("{} {}", t.v, y); }
