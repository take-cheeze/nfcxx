// rustc: E0502
// nfcxx: error
// The same with an impl inside a function.
#![allow(warnings)]
fn main() { struct L(i32); impl Extend<L> for String { fn extend<I: IntoIterator<Item = L>>(&mut self, i: I) { let r = &*self; self.push('a'); println!("{}", r); } }
 let mut s = String::new(); s.extend(vec![L(1)]); println!("{}", s); }
