// rustc: E0597
// nfcxx: error
// `&mut`s to a member of each element.
#![allow(warnings)]
struct S<'a> { a: &'a i32, b: &'a i32, c: &'a i32 }
fn main() { let x = 1; let mut v = vec![S { a: &x, b: &x, c: &x }]; { let t = 5; for r in v.iter_mut().map(|q| &mut q.c) { *r = &t; } } println!("{}", v[0].c); }
