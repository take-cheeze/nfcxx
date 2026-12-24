// rustc: E0597
// nfcxx: error
// A `&mut` to a member at an offset, returned by a closure.
#![allow(warnings)]
struct S<'a> { a: &'a i32, b: &'a i32, c: &'a i32 }
fn main() { let x = 1; let mut p = S { a: &x, b: &x, c: &x }; { let t = 5; let o = Some(&mut p).map(|q| &mut q.c); if let Some(r) = o { *r = &t; } } println!("{} {}", p.a, p.c); }
