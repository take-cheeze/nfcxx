// rustc: E0505
// nfcxx: error
// A struct moved while a borrow through its reference is live.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }

fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s,n:0}; let a = &mut w.r.x; let v = w; *a = 1; println!("{}", v.n);
}
