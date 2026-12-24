// rustc: ok
// nfcxx: ok
// A two-phase reborrow allows shared reads of its place until the call, and ends with the result.
struct C { n: i32 }
impl C { fn at(&mut self, k: i32) -> &mut i32 { self.n = k; &mut self.n } fn get(&self) -> i32 { self.n } }
fn f(c: &mut C) -> i32 { let r = c.at(c.get() + 1); *r = 3; c.get() }
fn main() { let mut c = C{n:1}; println!("{}", f(&mut c)); }
