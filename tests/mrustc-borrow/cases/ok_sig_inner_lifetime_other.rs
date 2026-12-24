// rustc: ok
// nfcxx: ok
// A lifetime inside an argument's type does not borrow the argument.
struct R<'a> { r: &'a i32, n: i32 }
fn pick<'a>(w: &R<'a>, o: &'a i32) -> &'a i32 { o }
fn val<'a>(w: R<'a>) -> &'a i32 { w.r }
fn main() { let x = 1; let y = 2; let r; { let mut w = R { r: &x, n: 0 }; r = pick(&w, &y); w.n = 2; } let q = val(R { r: &x, n: 1 }); println!("{}", *r + *q); }
