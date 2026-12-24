// rustc: ok
// nfcxx: refused
// References shared in an Rc<RefCell<Vec<&T>>>: refused.
use std::cell::RefCell;
use std::rc::Rc;
fn main() {
    let x = 1;
    let a = Rc::new(RefCell::new(Vec::new()));
    let b = a.clone();
    a.borrow_mut().push(&x);
    println!("{:?}", b.borrow().len());
}
