// rustc: E0597
// nfcxx: error
// A map holds a reference to a local that has ended.
use std::collections::HashMap;
fn main() {
    let mut h: HashMap<i32, &String> = HashMap::new();
    {
        let s = String::from("x");
        h.insert(1, &s);
    }
    println!("{}", h.len());
}
