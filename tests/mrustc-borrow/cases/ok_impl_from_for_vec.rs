// rustc: ok
// nfcxx: ok
// A valid impl of From for Vec.
#![allow(warnings)]
struct L(i32);
impl From<L> for Vec<i32> { fn from(l: L) -> Vec<i32> { let mut v = vec![1, 2]; v.push(l.0); v } }
fn main() { let v: Vec<i32> = Vec::from(L(1)); println!("{}", v.len()); }
