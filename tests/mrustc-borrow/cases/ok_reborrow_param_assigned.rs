// rustc: ok
// nfcxx: ok
// A reborrow made before the reference parameter is assigned stays valid beside one made after.
struct S { x: i32, y: i32 }
fn f<'a>(mut s: &'a mut S, t: &'a mut S, k: bool) -> i32 { let a = &mut s.x; s = t; let b = &mut s.x; *b = 2; *a = 1; s.x }
fn main() {
let mut s = S{x:1,y:2}; let mut t = S{x:3,y:4}; println!("{}", f(&mut s, &mut t, true));
}
