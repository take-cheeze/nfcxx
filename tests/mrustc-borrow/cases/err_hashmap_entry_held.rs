// rustc: E0499
// nfcxx: error
// The reference that or_insert returns is held over an insert.
use std::collections::HashMap;
fn main() {
    let mut h: HashMap<i32, i32> = HashMap::new();
    let r = h.entry(1).or_insert(0);
    h.insert(2, 2);
    *r += 1;
}
