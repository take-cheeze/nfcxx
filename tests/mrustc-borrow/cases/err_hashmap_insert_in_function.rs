// rustc: E0597
// nfcxx: error
// A function inserts its argument in the caller's map.
use std::collections::HashMap;
fn ins<'a>(m: &mut HashMap<i32, &'a String>, s: &'a String) {
    m.insert(1, s);
}
fn main() {
    let mut m = HashMap::new();
    {
        let s = String::from("x");
        ins(&mut m, &s);
    }
    println!("{}", m.len());
}
