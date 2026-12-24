// rustc: E0506
// nfcxx: error
// An enum of mutable references, written through one while the owner is written.
#![allow(warnings)]
enum Ei<'a> { L(&'a mut i32), R(&'a mut i64) }
fn bump(e: Ei) { match e { Ei::L(a) => *a += 1, Ei::R(b) => *b += 1 } }
fn main() { let mut a = 1; let mut v = vec![Ei::L(&mut a)]; a = 3; if let Some(e) = v.pop() { bump(e); } println!("{}", a); }
