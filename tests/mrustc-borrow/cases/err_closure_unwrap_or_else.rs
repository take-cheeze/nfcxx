// rustc: E0597
// nfcxx: error
// unwrap_or_else of a closure that returns a reference to its capture.
#![allow(warnings)]
fn main() { let r: &i32; { let t = 5; let o: Option<&i32> = None; r = o.unwrap_or_else(|| &t); } println!("{}", r); }
