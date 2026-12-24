// rustc: ok
// nfcxx: ok
// A borrow of another field does not conflict.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
fn inc(n: &mut i32) { *n += 1; }
fn f(w: &mut W) -> i32 { let a = &mut w.r.x; inc(&mut w.n); *a = 1; w.n }
fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s, n:0}; println!("{}", f(&mut w)); println!("{}", s.x);
}
