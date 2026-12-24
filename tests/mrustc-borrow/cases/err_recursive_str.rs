// rustc: E0502
// nfcxx: error
// The String that a tree refers to is changed.
#![allow(warnings)]
enum Ex<'a> { Var(&'a str), Add(Box<Ex<'a>>, Box<Ex<'a>>) }
fn n(e: &Ex) -> usize { match e { Ex::Var(s) => s.len(), Ex::Add(a, b) => n(a) + n(b) } }
fn main() { let mut s = String::from("x"); let e = Ex::Add(Box::new(Ex::Var(&s)), Box::new(Ex::Var("y"))); s.push('z'); println!("{}", n(&e)); }
