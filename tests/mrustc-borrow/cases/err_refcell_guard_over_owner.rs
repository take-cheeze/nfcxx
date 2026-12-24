// rustc: E0505
// nfcxx: error
// A guard of a RefCell in an Rc is used after that Rc is dropped.
use std::cell::RefCell;
use std::rc::Rc;
fn main() {
    let a = Rc::new(RefCell::new(vec![1]));
    let g = a.borrow();
    drop(a);
    println!("{}", g.len());
}
