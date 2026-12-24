// rustc: E0502
// nfcxx: error
// split_once gives two pieces.
#![allow(warnings)]
fn main() { let mut s = String::from("a b"); let p = s.split_once(' '); s.push('x'); if let Some((a, _b)) = p { println!("{}", a); } }
