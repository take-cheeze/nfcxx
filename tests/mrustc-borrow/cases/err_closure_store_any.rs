// rustc: E0597
// nfcxx: error
// The closure of any stores an item.
#![allow(warnings)]
fn main() { let z = 0; let mut last = &z; { let v = vec![1, 2]; let b = v.iter().any(|x| { last = x; *x > 1 }); println!("{}", b); } println!("{}", last); }
