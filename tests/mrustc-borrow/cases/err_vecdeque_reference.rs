// rustc: E0506
// nfcxx: error
// A VecDeque holds its elements' references.
use std::collections::*;
fn main() {
    let mut x = 5;
    let mut d: VecDeque<&i32> = VecDeque::new();
    d.push_back(&x);
    x = 6;
    println!("{:?} {}", d.pop_front(), x);
}
