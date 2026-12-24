// rustc: E0499
// nfcxx: error
// A reference moved away and assigned again: both loans are live.
struct S { x: i32, y: i32 }
fn f(s: &mut S, k: bool) -> i32 { let mut r = &mut s.x; let q = r; r = &mut s.x; *q = 1; *r = 2; s.x }
fn main() {
let mut s = S{x:1,y:2}; println!("{}", f(&mut s, true));
}
