// rustc: E0506
// nfcxx: error
// The drop of a Vec runs its elements' `impl Drop`, also inside an enum.
#![allow(warnings)]
use std::fmt;
struct G<'a>(&'a i32);
impl<'a> Drop for G<'a> { fn drop(&mut self) { println!("g{}", self.0); } }
struct S<'a> { r: &'a i32, n: i32 }
struct P { a: u8, b: i32 }
enum K<'a> { R(&'a i32), V(Vec<i32>), N }
enum Q<'a> { A(Vec<&'a i32>), B(i32) }
enum H<'a> { G(G<'a>), V(Vec<i32>) }
struct D<'a> { name: &'a str, items: Vec<i32> }
impl<'a> fmt::Display for D<'a> { fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result { write!(f, "{}:", self.name)?; for i in &self.items { write!(f, "{},", i)?; } Ok(()) } }
fn pick<'a>(v: &'a mut Vec<i32>, i: usize) -> Option<&'a mut i32> { v.get_mut(i) }
fn chk<'a>(s: &'a str) -> Result<&'a str, String> { if s.len() > 1 { Ok(&s[1..]) } else { Err(String::from("short")) } }
fn chk2<'a>(s: &'a str) -> Result<&'a str, String> { let t = chk(s)?; chk(t) }
fn sum(v: &[i32]) -> i32 { let mut n = 0; for x in v { n += *x; } n }
fn main() {
let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abcd");
let mut w = Vec::new(); w.push(H::G(G(&x))); x = 2; println!("{}", x);
}
