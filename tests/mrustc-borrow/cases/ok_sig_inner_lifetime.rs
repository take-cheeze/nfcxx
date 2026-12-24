// rustc: ok
// nfcxx: ok
// The result has the lifetime of what the struct holds, so it may outlive the struct.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct T<'a> { a: &'a mut S, b: &'a mut S }
struct R<'a> { r: &'a S, n: i32 }
fn i<'a>(w: &R<'a>) -> &'a i32 { &w.r.x }

fn main() {
let s = S{x:1,y:2}; let r; { let w = R{r:&s,n:0}; r = i(&w); } println!("{}", *r);
}
