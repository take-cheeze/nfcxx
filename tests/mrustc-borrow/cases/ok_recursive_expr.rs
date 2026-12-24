// rustc: ok
// nfcxx: ok
// An expression tree that owns itself is rebuilt.
#![allow(warnings)]
enum Ex { Num(i64), Add(Box<Ex>, Box<Ex>), Mul(Box<Ex>, Box<Ex>), Neg(Box<Ex>) }
fn ev(e: &Ex) -> i64 { match e { Ex::Num(n) => *n, Ex::Add(a, b) => ev(a) + ev(b), Ex::Mul(a, b) => ev(a) * ev(b), Ex::Neg(a) => -ev(a) } }
fn simp(e: Ex) -> Ex { match e { Ex::Neg(a) => match *a { Ex::Neg(b) => simp(*b), o => Ex::Neg(Box::new(simp(o))) }, Ex::Add(a, b) => Ex::Add(Box::new(simp(*a)), Box::new(simp(*b))), o => o } }
fn main() { let e = Ex::Add(Box::new(Ex::Num(2)), Box::new(Ex::Neg(Box::new(Ex::Neg(Box::new(Ex::Num(3))))))); println!("{}", ev(&simp(e))); }
