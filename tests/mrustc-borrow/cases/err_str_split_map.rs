// rustc: E0597
// nfcxx: error
// Structs made of the pieces.
#![allow(warnings)]
struct P<'a> { a: &'a str }
fn main() { let w: Vec<P>; { let s = String::from("a,b"); w = s.split(',').map(|x| P { a: x }).collect(); } println!("{}", w[0].a); }
