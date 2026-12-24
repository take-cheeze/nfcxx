// rustc: E0499
// nfcxx: error
// Two reborrows of one field through a reference in a tuple.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }

fn main() {
let mut s = S{x:1,y:2}; let t = (&mut s, 3); let a = &mut t.0.x; let b = &mut t.0.x; *a = 1; *b = 2; println!("{}", t.1);
}
