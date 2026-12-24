// rustc: ok
// nfcxx: ok
// That of a HashMap's may not.
use std::collections::*;
fn main() {
    let mut it = HashMap::new().into_iter();
    let x = 1;
    let mut b = HashMap::new();
    b.insert(1, &x);
    it = b.into_iter();
}
