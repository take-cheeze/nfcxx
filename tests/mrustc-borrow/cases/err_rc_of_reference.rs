// rustc: E0506
// nfcxx: error
// Every clone of an Rc<&T> holds the reference.
use std::rc::Rc;
fn main() {
    let mut x = 1;
    let a = Rc::new(&x);
    let b = a.clone();
    drop(a);
    x = 2;
    println!("{} {}", b, x);
}
