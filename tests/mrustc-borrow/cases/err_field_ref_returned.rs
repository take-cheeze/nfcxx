// rustc: E0506
// nfcxx: error
// Such a result keeps the whole struct borrowed, by the signature.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
fn g<'b>(w: &'b mut W) -> &'b mut i32 { &mut w.r.x }
fn f(w: &mut W) -> i32 { let a = g(w); w.r.y = 2; *a = 1; w.n }
fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s, n:0}; println!("{}", f(&mut w)); println!("{}", s.x);
}
