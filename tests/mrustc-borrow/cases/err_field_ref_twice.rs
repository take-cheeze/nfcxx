// rustc: E0499
// nfcxx: error
// Two reborrows of one field through a reference that a struct holds.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
fn f(w: &mut W) -> i32 { let a = &mut w.r.x; let b = &mut w.r.x; *a = 1; *b = 2; w.n }
fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s, n:0}; println!("{}", f(&mut w)); println!("{}", s.x);
}
