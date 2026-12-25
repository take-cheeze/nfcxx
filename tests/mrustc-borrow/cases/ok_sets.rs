// rustc: ok
// nfcxx: ok
// HashSet and BTreeSet.
use std::collections::*;
fn main() {
    let w = String::from("a b");
    let mut s: HashSet<&str> = HashSet::new();
    s.insert(&w);
    println!("{}", s.contains("a"));
    for x in &s {
        println!("{}", x);
    }
    let mut t: BTreeSet<i32> = BTreeSet::new();
    t.insert(3);
    for x in t.iter() {
        println!("{}", x);
    }
    println!("{:?}", t.first());
}
