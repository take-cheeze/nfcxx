// rustc: ok
// nfcxx: ok
// The same in a loop, one after the other.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct T<'a> { a: &'a mut S, b: &'a mut S }
struct R<'a> { r: &'a S, n: i32 }
fn f(s: &mut S) -> i32 { let mut w = W{r:&mut *s,n:0}; for i in 0..3 { let v = W{r:&mut *w.r,n:i}; v.r.x += v.n; w.n += 1; } w.r.x + w.n }
fn main() {
let mut s = S{x:1,y:2}; println!("{}", f(&mut s));
}
