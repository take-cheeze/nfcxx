// rustc: E0597
// nfcxx: error
// A fold that returns one of its items.
#![allow(warnings)]
fn main() { let r; { let v = vec![1, 2]; let z = 0; r = v.iter().fold(&z, |a, b| if a > b { a } else { b }); println!("{}", r); } println!("{}", r); }
