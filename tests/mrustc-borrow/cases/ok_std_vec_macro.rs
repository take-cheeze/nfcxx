// rustc: ok
// nfcxx: ok
// `vec![..]` of values, of structs, of references and with a repeat count.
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
    let mut v = vec![1, 2, 3]; v.push(4); println!("{} {}", v[0], v.len());
}
fn t1() {
    let a = 1; let b = 2; let v = vec![&a, &b]; println!("{}", v[0]);
}
fn t2() {
    let mut v = vec![0; 10]; v[2] = 5; println!("{}", v[2]);
}
fn t3() {
    let v = vec![P{x:1,y:2}, P{x:3,y:4}]; println!("{}", v[0].x + v[1].y);
}
fn main() {
    t0();
    t1();
    t2();
    t3();
}
