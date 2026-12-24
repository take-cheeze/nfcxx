// rustc: E0506
// nfcxx: refused
// A part of a list written while another reference into it lives.
#![allow(warnings)]
enum L { Cons(i32, Box<L>), Nil }
fn sum(l: &L) -> i32 { match l { L::Cons(v, n) => *v + sum(n), L::Nil => 0 } }
fn main() { let mut l = L::Cons(1, Box::new(L::Nil)); let r = match &l { L::Cons(v, _) => v, L::Nil => &0 }; l = L::Nil; println!("{}", r); println!("{}", sum(&l)); }
