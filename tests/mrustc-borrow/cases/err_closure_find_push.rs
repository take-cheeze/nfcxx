// rustc: E0502
// nfcxx: error
// What find gave borrows the Vec.
#![allow(warnings)]
fn main() { let mut v = vec![1, 2]; let f = v.iter().find(|x| **x == 2); v.push(3); if let Some(x) = f { println!("{}", x); } }
