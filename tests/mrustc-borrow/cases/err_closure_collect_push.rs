// rustc: E0502
// nfcxx: error
// A Vec collected from references keeps their owner borrowed.
#![allow(warnings)]
fn main() { let mut v = vec![1, 2]; let w: Vec<&i32> = v.iter().filter(|x| **x > 1).collect(); v.push(3); println!("{}", w.len()); }
