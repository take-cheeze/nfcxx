// rustc: ok
// nfcxx: ok
// The entry API, with vectors of references as values.
use std::collections::HashMap;
fn main() {
    let mut s = String::from("x");
    let mut h: HashMap<i32, Vec<&String>> = HashMap::new();
    h.entry(1).or_insert(Vec::new()).push(&s);
    h.entry(1).or_default().push(&s);
    println!("{}", h.len());
    s.push('a');
}
