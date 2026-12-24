// rustc: E0506
// nfcxx: error
// A result that is a copy of the reference the struct holds still keeps the struct borrowed.
struct R<'a> { r: &'a i32, n: i32 }
fn h<'b>(w: &'b R) -> &'b i32 { w.r }
fn main() { let x = 1; let mut w = R { r: &x, n: 0 }; let a = h(&w); w.n = 2; println!("{}", *a); }
