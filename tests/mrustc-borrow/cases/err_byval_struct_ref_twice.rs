// rustc: E0499
// nfcxx: error
// Two reborrows through a by-value struct's reference.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
fn f(w: W) -> i32 { let a = &mut w.r.x; let b = &mut w.r.x; *a = 1; *b = 2; w.n }
fn main() {
let mut s = S{x:1,y:2}; println!("{}", f(W{r:&mut s,n:0}));
}
