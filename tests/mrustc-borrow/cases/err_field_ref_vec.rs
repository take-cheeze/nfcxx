// rustc: E0502
// nfcxx: error
// A push through a struct's reference to a Vec while an element is borrowed.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct R<'a> { r: &'a S, n: i32 }
struct V<'a> { v: &'a mut Vec<i32>, n: i32 }
fn f(w: &mut V) -> i32 { let a = &w.v[0]; w.v.push(1); *a }
fn main() {
let mut v = Vec::new(); v.push(1); let mut w = V{v:&mut v,n:0}; println!("{}", f(&mut w) + w.n);
}
