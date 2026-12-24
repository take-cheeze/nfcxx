// rustc: E0506
// nfcxx: error
// A reborrow of what a struct's reference refers to, then a write through the struct.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
fn f(w: &mut W) -> i32 { let r = &mut *w.r; let a = &mut r.x; *a = 1; w.r.x = 2; r.y = 3; w.n }
fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s, n:0}; println!("{}", f(&mut w)); println!("{}", s.x);
}
