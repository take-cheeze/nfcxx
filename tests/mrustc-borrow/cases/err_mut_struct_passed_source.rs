// rustc: E0506
// nfcxx: error
// The caller still knows what the struct's reference refers to after such a call.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
fn g(w: &mut W) { w.n = 1; }

fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s,n:0}; g(&mut w); s.x = 3; w.r.x = 4; println!("{}", w.n);
}
