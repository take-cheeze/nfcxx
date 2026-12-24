// rustc: E0506
// nfcxx: error
// A function that assigns the whole struct with a new reference.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
fn z<'a>(w: &mut W<'a>, t: &'a mut S) { *w = W{r:t,n:3}; }

fn main() {
let mut t = S{x:7,y:8}; let mut s = S{x:1,y:2}; let mut w = W{r:&mut s,n:0}; z(&mut w, &mut t); t.x = 1; w.r.x = 2; println!("{}", w.n);
}
