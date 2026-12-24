// rustc: ok
// nfcxx: ok
// Methods that push through a reference to a Vec.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
struct V<'a> { v: &'a mut Vec<i32>, n: i32 }
impl<'a> V<'a> { fn add(&mut self, k: i32) { self.v.push(k); self.n += 1; } fn two(&mut self) { self.add(1); self.add(2); } fn len(&self) -> usize { self.v.len() } }
fn f(w: &mut V) -> usize { w.two(); w.add(3); w.len() }
fn main() {
let mut v = Vec::new(); let mut w = V{v:&mut v,n:0}; println!("{}", f(&mut w)); println!("{}", v.len());
}
