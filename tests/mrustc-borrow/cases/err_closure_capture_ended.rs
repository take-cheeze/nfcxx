// rustc: E0597
// nfcxx: error
// An adaptor keeps what its closure captured by reference.
#![allow(warnings)]
fn main() { let v = vec![1, 2]; let it; { let k = 5; it = v.iter().map(|x| x + k); } for x in it { println!("{}", x); } }
