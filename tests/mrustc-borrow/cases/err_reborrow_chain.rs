// rustc: E0506
// nfcxx: error
// A reborrow of a reborrow of a reference assigned on two paths, then a write through the first.
struct S { x: i32, y: i32 }
fn f(s: &mut S, t: &mut S, k: bool) -> i32 { let r = if k { &mut *s } else { &mut *t }; let q = &mut *r; let b = &mut q.x; r.x = 3; *b = 2; r.x }
fn main() {
let mut s = S{x:1,y:2}; let mut t = S{x:3,y:4}; println!("{}", f(&mut s, &mut t, true));
}
