// rustc: E0506
// nfcxx: error
// A result that comes through two functions keeps the struct borrowed.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
fn g2<'b>(w: &'b mut W) -> &'b mut i32 { &mut w.r.x }
fn g3<'b>(w: &'b mut W) -> &'b mut i32 { w.n = 1; g2(w) }
fn f(w: &mut W) -> i32 { let a = g3(w); w.r.y = 2; *a = 1; w.n }
fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s, n:0}; println!("{}", f(&mut w)); println!("{}", s.x);
}
