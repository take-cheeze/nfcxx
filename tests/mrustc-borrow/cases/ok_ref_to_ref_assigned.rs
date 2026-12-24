// rustc: ok
// nfcxx: ok
// A function that assigns through a &mut &mut.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
fn st<'a>(p: &mut &'a mut S, t: &'a mut S) { *p = t; }

fn main() {
let mut s = S{x:1,y:2}; let mut t = S{x:3,y:4}; let mut r = &mut s; st(&mut r, &mut t); r.x = 9; println!("{}", s.x + t.x);
}
