// rustc: E0502
// nfcxx: error
// entry stores its key in the map.
use std::collections::HashMap;
fn main() {
    let mut s = String::from("x");
    let mut h: HashMap<&str, i32> = HashMap::new();
    *h.entry(&s).or_insert(0) += 1;
    s.push('a');
    println!("{}", h.len());
}
