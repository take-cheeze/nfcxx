// rustc: ok
// nfcxx: ok
// What a shared reference refers to stays borrowable while the struct is mutably borrowed.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
fn h(w: &mut R) { w.n = 2; }

fn main() {
let s = S{x:1,y:2}; let mut w = R{r:&s,n:0}; let a = &w.r.x; h(&mut w); println!("{}", *a + w.n);
}
