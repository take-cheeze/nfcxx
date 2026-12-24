// rustc: ok
// nfcxx: ok
// A tree with string references, read by a function that calls itself.
#![allow(warnings)]
enum Ex<'a> { Var(&'a str), Add(Box<Ex<'a>>, Box<Ex<'a>>) }
fn n(e: &Ex) -> usize { match e { Ex::Var(s) => s.len(), Ex::Add(a, b) => n(a) + n(b) } }
fn main() { let mut s = String::from("x"); { let e = Ex::Add(Box::new(Ex::Var(&s)), Box::new(Ex::Var("y"))); println!("{}", n(&e)); } s.push('z'); println!("{}", s); }
