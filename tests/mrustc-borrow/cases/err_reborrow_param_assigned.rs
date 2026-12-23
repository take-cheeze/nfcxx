// rustc: E0506
// nfcxx: error
// A reborrow through a reference parameter that one branch assigns.
struct S { x: i32, y: i32 }
fn f<'a>(mut s: &'a mut S, t: &'a mut S, k: bool) -> i32 { if k { s = t; } let b = &mut s.x; s.x = 4; *b = 2; s.x }
fn main() {
let mut s = S{x:1,y:2}; let mut t = S{x:3,y:4}; println!("{}", f(&mut s, &mut t, true));
}
