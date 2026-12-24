// rustc: E0502
// nfcxx: error
// sort_by writes the elements.
#![allow(warnings)]
fn main() { let mut v = vec![3, 1]; let r = &v[0]; v.sort_by(|a, b| a.cmp(b)); println!("{}", r); }
