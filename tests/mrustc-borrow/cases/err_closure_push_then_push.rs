// rustc: E0502
// nfcxx: error
// The owner of items that a closure stored is changed.
#![allow(warnings)]
fn main() { let mut out: Vec<&i32> = Vec::new(); let mut v = vec![1, 2]; v.iter().for_each(|x| out.push(x)); v.push(3); println!("{}", out.len()); }
