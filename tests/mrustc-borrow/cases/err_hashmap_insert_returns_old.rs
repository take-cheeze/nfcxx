// rustc: E0502
// nfcxx: error
// insert gives back the reference that was there.
use std::collections::HashMap;
fn main() {
    let mut s = String::from("x");
    let t = String::new();
    let mut h: HashMap<i32, &String> = HashMap::new();
    h.insert(1, &s);
    let o = h.insert(1, &t);
    s.push('a');
    println!("{:?}", o);
}
