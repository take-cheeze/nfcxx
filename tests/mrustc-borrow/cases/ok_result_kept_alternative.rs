// rustc: ok
// nfcxx: ok
// A call's result on one branch and another borrow of the struct on the other.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct T<'a> { a: &'a mut S, b: &'a mut S }
struct R<'a> { r: &'a S, n: i32 }
fn g<'b>(w: &'b mut W) -> &'b mut i32 { &mut w.r.x }
fn f(w: &mut W) -> i32 { let a = if w.n > 0 { g(w) } else { &mut w.n }; *a = 4; w.n }
fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s, n:0}; println!("{}", f(&mut w)); println!("{}", s.x);
}
