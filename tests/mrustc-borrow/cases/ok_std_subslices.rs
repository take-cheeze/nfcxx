// rustc: ok
// nfcxx: ok
// Ranges of a Vec, of a slice and of a string.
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
    let mut v = vec![1, 2, 3]; let s = &v[1..]; println!("{} {}", s[0], s.len()); v.push(1);
}
fn t1() {
    let mut a = [1, 2, 3, 4]; let s = &mut a[1..3]; s[0] = 5; println!("{}", a[1]);
}
fn t2() {
    let a = [1, 2, 3, 4]; let s = &a[1..3]; println!("{}", s[0]);
}
fn t3() {
    let mut a = [1, 2, 3, 4]; let (l, r) = a.split_at_mut(2); l[0] = r[0]; println!("{}", a[0]);
}
fn t4() {
    let s = String::from("hello"); let t = &s[1..3]; println!("{}", t);
}
fn t5() {
    let a = [1, 2, 3, 4]; let s = &a[..]; let t = &s[..2]; let u = &t[1..=1]; println!("{}", u[0]);
}
fn main() {
    t0();
    t1();
    t2();
    t3();
    t4();
    t5();
}
