// rustc: ok
// nfcxx: ok
// A RefCell<Option<String>>, assigned and taken through its guards.
use std::cell::RefCell;
fn main() {
    let c: RefCell<Option<String>> = RefCell::new(None);
    *c.borrow_mut() = Some(String::from("a"));
    if let Some(s) = c.borrow().as_ref() {
        println!("{}", s);
    }
    let t = c.borrow_mut().take();
    println!("{}", t.is_some());
}
