// rustc: E0502
// nfcxx: error
// The map is changed in a loop over it.
use std::collections::HashMap;
fn main() {
    let mut h: HashMap<i32, i32> = HashMap::new();
    h.insert(1, 1);
    for (k, _) in &h {
        h.remove(k);
    }
}
