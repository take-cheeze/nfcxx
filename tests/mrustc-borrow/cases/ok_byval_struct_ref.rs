// rustc: ok
// nfcxx: ok
// A by-value struct whose reference the function writes through.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
fn k(w: W) { w.r.x = 5; w.r.y += 1; }

fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s,n:0}; k(w); println!("{}", s.x);
}
