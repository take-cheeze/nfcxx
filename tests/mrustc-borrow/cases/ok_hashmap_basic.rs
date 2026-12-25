// rustc: ok
// nfcxx: ok
// insert, get, get_mut, indexing and remove of a HashMap.
use std::collections::HashMap;
fn main() {
    let mut h: HashMap<String, i32> = HashMap::new();
    h.insert(String::from("a"), 1);
    if let Some(v) = h.get_mut("a") {
        *v += 1;
    }
    println!("{}", h.len());
    println!("{:?}", h.get("a"));
    println!("{}", h["a"]);
    println!("{}", h.contains_key("b"));
    println!("{:?}", h.remove("a"));
}
