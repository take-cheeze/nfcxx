// rustc: E0506
// nfcxx: error
// The impl Drop of an enum with references in several variants uses them.
#![allow(warnings)]
struct G<'a>(&'a i32); impl<'a> Drop for G<'a> { fn drop(&mut self) { println!("{}", self.0); } }
enum H<'a> { A(&'a i32), B(G<'a>) }
fn main() { let mut x = 1; let mut v = Vec::new(); v.push(H::B(G(&x))); x = 2; }
