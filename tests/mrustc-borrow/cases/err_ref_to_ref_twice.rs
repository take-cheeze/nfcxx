// rustc: E0499
// nfcxx: error
// Two reborrows through a &mut &mut parameter.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
fn f(p: &mut &mut S) -> i32 { let a = &mut p.x; let b = &mut p.x; *a = 1; *b = 2; p.y }
fn main() {
let mut s = S{x:1,y:2}; let mut r = &mut s; println!("{}", f(&mut r));
}
