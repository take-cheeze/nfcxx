// rustc: ok
// nfcxx: ok
// `iter_mut`, `for x in &mut v`, and the same over a Vec of references.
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
fn t0() {
    let mut v = vec![1, 2, 3]; for x in &mut v { *x += 1; } println!("{}", v[0]);
}
fn t1() {
    let v = vec![1, 2, 3]; let mut n = 0; for x in v { n += x; } println!("{}", n);
}
fn t2() {
    let mut v = vec![1, 2, 3]; for x in v.iter_mut() { *x += 1; } println!("{}", v[0]);
}
fn t3() {
    let a = 1; let b = 2; let mut v = Vec::new(); v.push(&a); v[0] = &b; println!("{}", v[0]);
}
fn t4() {
    let a = 1; let b = 2; let mut v = Vec::new(); v.push(&a); for x in v.iter_mut() { *x = &b; } println!("{}", v[0]);
}
fn t5() {
    let mut v = vec![3, 1, 2]; v.sort(); v.reverse(); println!("{}", v[0]);
}
fn main() {
    t0();
    t1();
    t2();
    t3();
    t4();
    t5();
}
