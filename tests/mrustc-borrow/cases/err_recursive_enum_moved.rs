// rustc: E0382
// nfcxx: error
// A recursive enum used after its payload was moved out.
#![allow(warnings)]
enum L { C(i32, Box<L>), N } fn eat(l: L) {}
fn main() { let l = L::C(1, Box::new(L::N)); match l { L::C(a, b) => eat(*b), L::N => {} } eat(l); }
