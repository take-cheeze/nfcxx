// rustc: E0506
// nfcxx: error
// A write through a reference assigned on three paths while a reborrow of it is live.
struct S { x: i32, y: i32 }
fn f(s: &mut S, t: &mut S, k: bool) -> i32 { let r; if k { r = &mut s.x; } else if t.x > 0 { r = &mut s.x; } else { r = &mut t.y; } let p = &mut *r; *r = 5; *p = 4; s.x + t.y }
fn main() {
let mut s = S{x:1,y:2}; let mut t = S{x:3,y:4}; println!("{}", f(&mut s, &mut t, true));
}
