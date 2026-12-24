// rustc: ok
// nfcxx: ok
// A reborrow through a struct's reference in each iteration.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
fn f(w: &mut W) -> i32 { for i in 0..3 { let a = &mut w.r.x; *a += i; w.r.y += 1; } w.r.x }
fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s, n:0}; println!("{}", f(&mut w)); println!("{}", s.x);
}
