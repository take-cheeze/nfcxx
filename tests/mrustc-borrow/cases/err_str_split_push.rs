// rustc: E0502
// nfcxx: error
// The pieces borrow the String.
#![allow(warnings)]
fn main() { let mut s = String::from("a,b"); let v: Vec<&str> = s.split(',').collect(); s.push('c'); println!("{}", v.len()); }
