// rustc: E0499
// nfcxx: error
// A local struct built on two paths, each holding another reference.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
fn f(s: &mut S) -> i32 { let k = s.x > 0; let mut t = S{x:1,y:1}; let w = if k { W{r:&mut *s,n:1} } else { W{r:&mut t,n:2} }; let a = &mut w.r.x; let b = &mut w.r.x; *a = 1; *b = 2; w.n }
fn main() {
let mut s = S{x:1,y:2}; println!("{}", f(&mut s));
}
