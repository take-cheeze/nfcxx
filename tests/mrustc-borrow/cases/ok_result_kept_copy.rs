// rustc: ok
// nfcxx: ok
// The struct is free again after the last use of such a result.
struct R<'a> { r: &'a i32, n: i32 }
fn h<'b>(w: &'b R) -> &'b i32 { w.r }
fn main() { let x = 1; let mut w = R { r: &x, n: 0 }; let a = h(&w); println!("{}", *a); w.n = 2; }
