// rustc: E0597
// nfcxx: error
// Option::map of a closure that returns a reference to its capture.
#![allow(warnings)]
fn main() { let r: Option<&i32>; { let t = 5; let o = Some(1); r = o.map(|_x| &t); } if let Some(x) = r { println!("{}", x); } }
