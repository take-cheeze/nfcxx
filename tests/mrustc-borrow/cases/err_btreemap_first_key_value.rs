// rustc: E0502
// nfcxx: error
// What first_key_value returned is held over clear.
use std::collections::BTreeMap;
fn main() {
    let mut b: BTreeMap<i32, String> = BTreeMap::new();
    b.insert(1, String::new());
    let f = b.first_key_value().unwrap();
    b.clear();
    println!("{}", f.1);
}
