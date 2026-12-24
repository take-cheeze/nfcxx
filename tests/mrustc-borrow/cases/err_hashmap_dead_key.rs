// rustc: E0597
// nfcxx: error
// The same for a key.
use std::collections::HashMap;
fn main() {
    let mut h: HashMap<&str, i32> = HashMap::new();
    {
        let s = String::from("x");
        h.insert(&s, 1);
    }
    println!("{}", h.len());
}
