// rustc: E0502
// nfcxx: error
// A set holds its elements' references.
use std::collections::*;
fn main() {
    let mut w = String::from("a b");
    let mut s: HashSet<&str> = HashSet::new();
    s.insert(&w);
    w.push('c');
    println!("{}", s.len());
}
