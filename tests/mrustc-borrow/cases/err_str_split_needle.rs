// rustc: E0597
// nfcxx: error
// The iterator keeps the pattern too.
#![allow(warnings)]
fn main() { let s = String::from("a b"); let mut it; { let n = String::from(" "); it = s.split(n.as_str()); } println!("{}", it.next().is_some()); }
