// rustc: E0506
// nfcxx: error
// A second struct holding a reborrow of the first one's reference.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct T<'a> { a: &'a mut S, b: &'a mut S }
struct R<'a> { r: &'a S, n: i32 }
fn f(s: &mut S) -> i32 { let mut w = W{r:&mut *s,n:1}; let v = W{r:&mut *w.r,n:2}; w.r.x = 4; v.r.x = 3; w.n }
fn main() {
let mut s = S{x:1,y:2}; println!("{}", f(&mut s));
}
