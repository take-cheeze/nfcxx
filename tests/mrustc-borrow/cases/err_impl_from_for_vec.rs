// rustc: E0502
// nfcxx: error
// A program's impl of a library trait for a library type is checked: it is not the library's.
#![allow(warnings)]
struct L(i32);
impl From<L> for Vec<i32> { fn from(l: L) -> Vec<i32> { let mut v = vec![1, 2]; let r = &v[0]; v.push(3); println!("{}", r); v } }
fn main() { let v: Vec<i32> = Vec::from(L(1)); println!("{}", v.len()); }
