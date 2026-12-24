// rustc: ok
// nfcxx: ok
// `impl Display`, derived Debug, `format!` and `clone`.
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
    let n = N{name:String::new(),v:vec![1],n:1}; let m = n.clone(); println!("{}", m.n + n.n);
}
fn t1() {
    let p = P{x:1,y:2}; println!("{:?}", p); let n = N{name:String::new(),v:vec![1],n:1}; println!("{:?}", n);
}
fn t2() {
    let w = W(1); println!("{} {:?}", w, w);
}
fn t3() {
    let w = W(1); let s = format!("{}-{}", w, 2); println!("{}", s);
}
fn main() {
    t0();
    t1();
    t2();
    t3();
}
