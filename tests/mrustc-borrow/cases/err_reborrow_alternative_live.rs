// rustc: E0499
// nfcxx: error
// The place is borrowed again on one path while a reborrow of its first loan is still used.
struct S { x: i32, y: i32 }
fn f(s: &mut S, k: bool) -> i32 { let mut r = &mut s.x; let old = &mut *r; if k { r = &mut s.x; } *r = 1; *old = 2; s.x }
fn main() {
let mut s = S{x:1,y:2}; println!("{}", f(&mut s, true));
}
