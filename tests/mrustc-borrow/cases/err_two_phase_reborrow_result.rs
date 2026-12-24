// rustc: E0502
// nfcxx: error
// The result of a method called through a &mut parameter keeps its receiver's reborrow live.
struct C { n: i32 }
impl C { fn at(&mut self, k: i32) -> &mut i32 { self.n = k; &mut self.n } fn get(&self) -> i32 { self.n } }
fn f(c: &mut C) -> i32 { let r = c.at(1); let k = c.get(); *r = 3; k }
fn main() { let mut c = C{n:1}; println!("{}", f(&mut c)); }
