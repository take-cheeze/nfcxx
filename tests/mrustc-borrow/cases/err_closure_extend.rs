// rustc: E0597
// nfcxx: error
// extend keeps the items.
#![allow(warnings)]
fn main() { let mut w: Vec<&i32> = Vec::new(); { let v = vec![1]; w.extend(v.iter().filter(|x| **x > 0)); } println!("{}", w.len()); }
