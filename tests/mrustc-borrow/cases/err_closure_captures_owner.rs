// rustc: E0502
// nfcxx: error
// The closure changes the Vec whose items it gets.
#![allow(warnings)]
fn main() { let mut v = vec![1, 2]; v.iter().for_each(|x| v.push(*x)); println!("{}", v.len()); }
