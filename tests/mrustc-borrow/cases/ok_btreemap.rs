// rustc: ok
// nfcxx: ok
// The same model for a BTreeMap.
use std::collections::BTreeMap;
fn main() {
    let mut b: BTreeMap<i32, String> = BTreeMap::new();
    b.insert(1, String::new());
    for (k, v) in &b {
        println!("{}{}", k, v);
    }
    for v in b.values_mut() {
        v.push('d');
    }
    println!("{:?} {:?}", b.get(&1), b.first_key_value());
    b.entry(3).or_insert(String::new()).push('c');
    for (k, v) in b {
        println!("{}{}", k, v);
    }
}
