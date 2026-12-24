// rustc: E0502
// nfcxx: error
// The same with a shared borrow through the reference.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
fn g(w: &mut W) { w.n = 1; }
fn f(w: &mut W) -> i32 { let a = &w.r.x; g(w); *a }
fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s, n:0}; println!("{}", f(&mut w)); println!("{}", s.x);
}
