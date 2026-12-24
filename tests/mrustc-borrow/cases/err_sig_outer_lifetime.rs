// rustc: E0597
// nfcxx: error
// The result has the lifetime of the borrow of the struct, so it may not outlive it.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct T<'a> { a: &'a mut S, b: &'a mut S }
struct R<'a> { r: &'a S, n: i32 }
fn i<'a,'b>(w: &'b R<'a>) -> &'b i32 { &w.r.x }

fn main() {
let s = S{x:1,y:2}; let r; { let w = R{r:&s,n:0}; r = i(&w); } println!("{}", *r);
}
