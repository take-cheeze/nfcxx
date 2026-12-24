// rustc: E0515
// nfcxx: error
// A closure that returns a reference to its own local.
#![allow(warnings)]
fn main() { let v = vec![1]; let w: Vec<&i32> = v.iter().map(|x| { let y = *x + 1; &y }).collect(); println!("{}", w.len()); }
