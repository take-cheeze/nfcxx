// rustc: ok
// nfcxx: ok
// `?` on Option and Result.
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
fn f(n: i32) -> Result<i32, String> { if n > 0 { Ok(n) } else { Err(String::from("neg")) } }
fn g(n: i32) -> Result<i32, String> { let a = f(n)?; let b = f(a - 1)?; Ok(a + b) }
fn h(v: &Vec<i32>) -> Option<i32> { let a = v.first()?; let b = v.get(1)?; Some(*a + *b) }
fn t0() {
    match g(2) { Ok(n) => println!("{}", n), Err(e) => println!("{}", e) } if let Some(n) = h(&vec![1, 2]) { println!("{}", n); }
}
fn main() {
    t0();
}
