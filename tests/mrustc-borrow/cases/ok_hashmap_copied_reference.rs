// rustc: ok
// nfcxx: ok
// A reference copied out of a map outlives the map's borrow.
use std::collections::HashMap;
fn main() {
    let s = String::from("x");
    let mut h: HashMap<i32, &String> = HashMap::new();
    h.insert(1, &s);
    let g: &String = *h.get(&1).unwrap();
    h.clear();
    println!("{}", g);
}
