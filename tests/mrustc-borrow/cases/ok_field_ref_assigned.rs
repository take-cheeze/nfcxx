// rustc: ok
// nfcxx: ok
// A struct's reference assigned between two reborrows through it.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
fn f(s: &mut S) -> i32 { let mut t = S{x:5,y:6}; let mut w = W{r:&mut *s,n:1}; let a = &mut w.r.x; *a = 1; w.r = &mut t; let b = &mut w.r.x; *b = 2; w.r.y }
fn main() {
let mut s = S{x:1,y:2}; println!("{}", f(&mut s));
}
