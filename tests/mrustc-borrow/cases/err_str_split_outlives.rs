// rustc: E0597
// nfcxx: error
// A piece of a String that ended.
#![allow(warnings)]
fn main() { let p; { let s = String::from("a,b"); p = s.split(',').next(); } println!("{}", p.is_some()); if let Some(x) = p { println!("{}", x); } }
