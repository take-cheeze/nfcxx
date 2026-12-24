// rustc: ok
// nfcxx: ok
// A shared result leaves the struct readable.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct T<'a> { a: &'a mut S, b: &'a mut S }
struct R<'a> { r: &'a S, n: i32 }
fn h<'b>(w: &'b W) -> &'b i32 { &w.r.x }
fn f(w: &mut W) -> i32 { let a = h(w); let k = w.r.y; let j = w.n; *a + k + j }
fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s, n:0}; println!("{}", f(&mut w)); println!("{}", s.x);
}
