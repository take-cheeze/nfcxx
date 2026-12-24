// rustc: ok
// nfcxx: ok
// A reference to the same place from either branch: its two loans are alternatives.
struct S { x: i32, y: i32 }
fn f(s: &mut S, k: bool) -> i32 { let r = if k { &mut s.x } else { &mut s.x }; *r = 1; s.x }
fn main() {
let mut s = S{x:1,y:2}; println!("{}", f(&mut s, true));
}
