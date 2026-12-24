// rustc: E0506
// nfcxx: error
// A result borrowed through a by-value struct's reference.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
fn k<'a>(w: W<'a>) -> &'a mut i32 { &mut w.r.x }

fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s,n:0}; let a = k(w); s.y = 1; *a = 3; println!("{}", s.x);
}
