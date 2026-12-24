// rustc: E0502
// nfcxx: error
// The same with a generic impl.
#![allow(warnings)]
mod m { pub struct L(pub i32);
 impl<T: Clone + Default> From<L> for Vec<T> { fn from(l: L) -> Vec<T> { let mut v = vec![T::default()]; let r = &v[0]; v.push(T::default()); let q = r.clone(); v } } }
fn main() { let v: Vec<i32> = Vec::from(m::L(1)); println!("{}", v.len()); }
