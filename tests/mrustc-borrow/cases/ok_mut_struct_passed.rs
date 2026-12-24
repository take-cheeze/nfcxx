// rustc: ok
// nfcxx: ok
// A struct passed as &mut to a function that leaves its reference alone.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
fn g(w: &mut W) { w.n = 1; }
fn f(w: &mut W) -> i32 { g(w); w.r.x = 2; w.r.x + w.n }
fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s, n:0}; println!("{}", f(&mut w)); println!("{}", s.x);
}
