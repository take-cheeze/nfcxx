// rustc: E0502
// nfcxx: error
// retain moves the elements.
#![allow(warnings)]
fn main() { let mut out: Vec<i32> = Vec::new(); let mut v = vec![1, 2]; let r = &v[0]; v.retain(|x| { out.push(*x); *x > 1 }); println!("{} {}", out.len(), r); }
