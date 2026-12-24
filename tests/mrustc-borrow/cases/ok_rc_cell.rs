// rustc: ok
// nfcxx: ok
// An Rc<Cell<i32>> is set through a clone.
use std::cell::Cell;
use std::rc::Rc;
fn main() {
    let a = Rc::new(Cell::new(1));
    let b = a.clone();
    a.set(a.get() + 1);
    println!("{}", b.get());
}
