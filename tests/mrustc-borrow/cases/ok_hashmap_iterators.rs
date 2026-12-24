// rustc: ok
// nfcxx: ok
// The iterators of a HashMap.
use std::collections::HashMap;
fn main() {
    let mut h: HashMap<String, i32> = HashMap::new();
    h.insert(String::from("a"), 1);
    for (k, v) in &h {
        println!("{}{}", k, v);
    }
    for (k, v) in h.iter_mut() {
        *v += 1;
        println!("{}", k);
    }
    for v in h.values_mut() {
        *v += 1;
    }
    for v in h.values() {
        println!("{}", v);
    }
    for k in h.keys() {
        println!("{}", k);
    }
    for (k, v) in h {
        println!("{}{}", k, v);
    }
}
