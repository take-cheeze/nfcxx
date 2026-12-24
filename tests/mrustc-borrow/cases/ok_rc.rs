// rustc: ok
// nfcxx: ok
// Clones of an Rc, one of which outlives the other.
use std::rc::Rc;
fn main() {
    let a = Rc::new(String::from("x"));
    let b = a.clone();
    let c = Rc::clone(&a);
    println!("{} {} {}", a, b.len(), Rc::strong_count(&c));
    drop(a);
    println!("{}", *b);
}
