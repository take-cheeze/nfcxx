// rustc: E0597
// nfcxx: error
// The items of a map are references into what the closure captured.
#![allow(warnings)]
fn main() { let v = vec![0usize, 1]; let w: Vec<&i32>; { let t = vec![10, 20]; w = v.iter().map(|i| t.get(*i).unwrap()).collect(); } println!("{}", w.len()); }
