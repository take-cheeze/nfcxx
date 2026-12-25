// rustc: ok
// nfcxx: ok
// Weak references to a shared value.
use std::rc::{Rc, Weak};
fn main() {
    let a = Rc::new(String::from("x"));
    let w: Weak<String> = Rc::downgrade(&a);
    if let Some(s) = w.upgrade() {
        println!("{}", s);
    }
    drop(a);
    println!("{}", w.upgrade().is_none());
}
