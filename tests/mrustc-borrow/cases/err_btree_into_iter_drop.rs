// rustc: E0597
// nfcxx: error
// The drop of a BTreeMap's IntoIter may use its references (no may_dangle).
use std::collections::*;
fn main() {
    let mut it = BTreeMap::new().into_iter();
    let x = 1;
    let mut b = BTreeMap::new();
    b.insert(1, &x);
    it = b.into_iter();
}
