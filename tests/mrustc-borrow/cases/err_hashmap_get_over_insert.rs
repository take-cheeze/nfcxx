// rustc: E0502
// nfcxx: error
// What get returned is held over an insert.
use std::collections::HashMap;
fn main() {
    let mut h: HashMap<i32, i32> = HashMap::new();
    h.insert(1, 1);
    let r = h.get(&1);
    h.insert(2, 2);
    println!("{:?}", r);
}
