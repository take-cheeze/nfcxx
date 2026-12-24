// rustc: E0502
// nfcxx: error
// A method called on a reference assigned on two paths while a field of it is borrowed.
struct S { x: i32, y: i32 }
impl S { fn set(&mut self, v: i32) { self.x = v; } fn get(&self) -> i32 { self.x } }
fn f(s: &mut S, t: &mut S, k: bool) -> i32 { let r = if k { &mut *s } else { &mut *t }; let p = &r.x; r.set(4); *p }
fn main() {
let mut s = S{x:1,y:2}; let mut t = S{x:3,y:4}; println!("{}", f(&mut s, &mut t, true));
}
