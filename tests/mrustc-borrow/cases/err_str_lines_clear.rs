// rustc: E0502
// nfcxx: error
// The iterator of lines borrows the String.
#![allow(warnings)]
fn main() { let mut s = String::from("a\nb"); let mut it = s.lines(); s.clear(); println!("{}", it.next().is_some()); }
