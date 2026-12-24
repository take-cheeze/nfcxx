// rustc: E0502
// nfcxx: error
// A store through get_mut replaces one value; the others keep theirs.
use std::collections::HashMap;
fn main() {
    let mut s = String::from("x");
    let t = String::new();
    let mut h: HashMap<i32, &String> = HashMap::new();
    h.insert(1, &s);
    h.insert(2, &s);
    if let Some(v) = h.get_mut(&1) {
        *v = &t;
    }
    s.push('a');
    println!("{:?}", h.get(&2));
}
