// rustc: E0506
// nfcxx: error
// What it assigned stays borrowed.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
fn sw<'a>(w: &mut W<'a>, t: &'a mut S) { w.r = t; }

fn main() {
let mut s = S{x:1,y:2}; let mut t = S{x:5,y:6}; let mut w = W{r:&mut s,n:0}; sw(&mut w, &mut t); t.x = 3; w.r.x = 9; println!("{}", w.n);
}
