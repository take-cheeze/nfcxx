// rustc: E0506
// nfcxx: error
// A call's result into what a struct's reference refers to keeps the struct itself borrowed.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct T<'a> { a: &'a mut S, b: &'a mut S }
struct R<'a> { r: &'a S, n: i32 }
fn g<'b>(w: &'b mut W) -> &'b mut i32 { &mut w.r.x }
fn f(w: &mut W) -> i32 { let a = g(w); w.n = 3; *a = 1; w.n }
fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s, n:0}; println!("{}", f(&mut w)); println!("{}", s.x);
}
