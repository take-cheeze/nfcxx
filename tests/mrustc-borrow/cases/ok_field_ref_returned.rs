// rustc: ok
// nfcxx: ok
// A function that returns a reborrow through a struct's reference.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
fn g<'b>(w: &'b mut W) -> &'b mut i32 { &mut w.r.x }
fn f(w: &mut W) -> i32 { let a = g(w); *a = 1; w.r.y = 2; w.n }
fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s, n:0}; println!("{}", f(&mut w)); println!("{}", s.x);
}
