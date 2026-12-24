// rustc: E0502
// nfcxx: error
// or_insert stores its argument in the map.
use std::collections::HashMap;
fn main() {
    let mut s = String::from("x");
    let mut h: HashMap<i32, &String> = HashMap::new();
    h.entry(1).or_insert(&s);
    s.push('a');
    println!("{:?}", h.get(&1));
}
