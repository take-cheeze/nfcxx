// rustc: E0597
// nfcxx: error
// The second iterator of a zip.
#![allow(warnings)]
fn main() { let a = vec![1]; let w: Vec<(&i32, &i32)>; { let b = vec![2]; w = a.iter().zip(b.iter()).collect(); } println!("{}", w.len()); }
