// rustc: E0597
// nfcxx: error
// What it assigned does not live as long as the struct.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
fn sw<'a>(w: &mut W<'a>, t: &'a mut S) { w.r = t; }

fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s,n:0}; { let mut t = S{x:7,y:8}; sw(&mut w, &mut t); } println!("{}", w.r.x);
}
