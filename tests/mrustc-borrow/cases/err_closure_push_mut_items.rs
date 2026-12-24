// rustc: E0499
// nfcxx: error
// The items of iter_mut stored by a closure are `&mut`s.
#![allow(warnings)]
fn main() { let mut v = vec![1, 2]; let mut out: Vec<&mut i32> = Vec::new(); v.iter_mut().for_each(|x| out.push(x)); v[0] = 5; *out[0] = 6; println!("{}", v.len()); }
