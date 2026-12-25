// rustc: E0506
// nfcxx: error
// A Result with a reference in both variants, unwrapped.
#![allow(warnings)]
fn f<'a>(a: &'a i32, b: &'a i32, k: bool) -> Result<&'a i32, &'a i32> { if k { Ok(a) } else { Err(b) } }
fn main() { let mut x = 1; let y = 2; let r = f(&x, &y, true).unwrap(); x = 2; println!("{}", r); }
