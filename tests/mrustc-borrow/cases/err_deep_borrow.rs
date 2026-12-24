// rustc: E0499
// nfcxx: error
// A borrow of the whole struct conflicts with a live borrow through its reference, whatever the callee does.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
fn g(w: &mut W) { w.n = 1; }
fn f(w: &mut W) -> i32 { let a = &mut w.r.x; g(w); *a = 3; w.n }
fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s, n:0}; println!("{}", f(&mut w)); println!("{}", s.x);
}
