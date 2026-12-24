// rustc: E0597
// nfcxx: error
// The same through a function of the program.
#![allow(warnings)]
struct S<'a> { a: &'a i32, b: &'a i32, c: &'a i32 }
fn g<'b, 'a>(o: Option<&'b mut S<'a>>) -> Option<&'b mut &'a i32> { o.map(|q| &mut q.c) }
fn main() { let x = 1; let mut p = S { a: &x, b: &x, c: &x }; { let t = 5; if let Some(r) = g(Some(&mut p)) { *r = &t; } } println!("{}", p.c); }
