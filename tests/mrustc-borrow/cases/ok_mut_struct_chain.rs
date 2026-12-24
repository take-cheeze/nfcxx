// rustc: ok
// nfcxx: ok
// A &mut struct handed on through three functions.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
fn a1(w: &mut W) { w.r.x += 1; w.n += 1; }
fn a2(w: &mut W) { a1(w); a1(w); }
fn a3(w: &mut W) { a2(w); w.r.y = 2; a1(w); }
fn f(w: &mut W) -> i32 { a3(w); a2(w); w.r.x + w.n }
fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s, n:0}; println!("{}", f(&mut w)); println!("{}", s.x);
}
