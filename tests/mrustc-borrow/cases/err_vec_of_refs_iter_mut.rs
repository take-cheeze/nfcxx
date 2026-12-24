// rustc: E0506
// nfcxx: error
// A reference stored through a mutable iterator.
#![allow(warnings)]
use std::fmt;
#[derive(Clone, Copy, Debug, PartialEq)]
struct P { x: i32, y: i32 }
#[derive(Debug, Clone)]
struct N { name: String, v: Vec<i32>, n: i32 }
struct R<'a> { r: &'a i32, n: i32 }
enum E { A(Vec<i32>), B(Box<i32>), C }
struct W(i32);
impl fmt::Display for W { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { write!(f, "W{}", self.0)?; write!(f, "!") } }
impl fmt::Debug for W { fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result { f.write_str("w") } }
fn main() {
let a = 1; let mut b = 2; let mut v = Vec::new(); v.push(&a); for x in v.iter_mut() { *x = &b; } b = 3; println!("{}", v[0]);
}
