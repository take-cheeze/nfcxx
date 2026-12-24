// rustc: ok
// nfcxx: ok
// Containers of structs, of enums, of `&mut T`, of Strings and of containers.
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
    let b = Box::new(E::A(Vec::new())); if let E::A(v) = &*b { println!("{}", v.len()); }
}
fn t1() {
    let mut b = Box::new(N{name:String::from("a"),v:Vec::new(),n:1}); b.v.push(1); println!("{}", b.v.len());
}
fn t2() {
    let mut b = Box::new(P{x:1,y:2}); b.x = 5; let r = &b.y; println!("{}", r); let p = *b; println!("{}", p.x);
}
fn t3() {
    let mut v = vec![1, 2]; if let Some(x) = v.get(0) { println!("{}", x); } if let Some(x) = v.get_mut(1) { *x = 1; } v.push(1);
}
fn t4() {
    let mut a = 1; let mut b = 2; { let mut v = Vec::new(); v.push(&mut a); v.push(&mut b); *v[0] = 3; for x in v.iter_mut() { **x += 1; } if let Some(p) = v.pop() { *p = 9; } } println!("{} {}", a, b);
}
fn t5() {
    let mut v = Vec::new(); v.push(P{x:1,y:2}); if let Some(p) = v.pop() { println!("{}", p.x); } if let Some(p) = v.first() { println!("{}", p.x); }
}
fn t6() {
    let mut v = Vec::new(); v.push(N{name:String::from("a"),v:Vec::new(),n:1}); v[0].v.push(1); v[0].name.push_str("b"); for q in &v { println!("{} {}", q.name, q.v.len()); }
}
fn t7() {
    let a = 1; let mut v = Vec::new(); v.push(R{r:&a,n:1}); println!("{}", v[0].r);
}
fn t8() {
    let mut v = Vec::new(); v.push(String::from("a")); v.push("b".to_string()); for s in &v { println!("{}", s); } let l = v[0].len(); println!("{}", l);
}
fn t9() {
    let mut v = Vec::new(); v.push(P{x:1,y:2}); v[0].x = 5; let p = &mut v[0]; p.y = 1; for q in &v { println!("{}", q.x); } let o = v.pop(); println!("{}", v.len());
}
fn t10() {
    let mut v = Vec::new(); v.push(E::C); v.push(E::B(Box::new(1))); for e in &v { match e { E::B(b) => println!("{}", b), _ => {} } }
}
fn t11() {
    let mut v = Vec::new(); v.push(vec![1]); v[0].push(2); let r = &v[0]; println!("{}", r[1]); let t = v[0][1]; println!("{}", t);
}
fn main() {
    t0();
    t1();
    t2();
    t3();
    t4();
    t5();
    t6();
    t7();
    t8();
    t9();
    t10();
    t11();
}
