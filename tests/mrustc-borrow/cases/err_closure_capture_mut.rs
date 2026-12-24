// rustc: E0502
// nfcxx: error
// An adaptor keeps the `&mut` of what its closure changes.
#![allow(warnings)]
fn main() { let mut n = 0; let v = vec![1, 2]; let it = v.iter().map(|x| { n += x; *x }); println!("{}", n); let s: i32 = it.sum(); println!("{}", s); }
