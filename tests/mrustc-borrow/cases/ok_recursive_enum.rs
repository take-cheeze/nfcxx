// rustc: ok
// nfcxx: ok
// A list as a recursive enum.
#![allow(warnings)]
enum L { Cons(i32, Box<L>), Nil }
fn sum(l: &L) -> i32 { match l { L::Cons(v, n) => *v + sum(n), L::Nil => 0 } }
fn main() { let l = L::Cons(1, Box::new(L::Cons(2, Box::new(L::Nil)))); println!("{}", sum(&l)); }
