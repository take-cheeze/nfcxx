// rustc: E0597
// nfcxx: refused
// A reference stored through one clone is seen through the other. Such a value is refused.
use std::cell::Cell;
use std::rc::Rc;
fn main() {
    let z = 0;
    let a = Rc::new(Cell::new(&z));
    let b = a.clone();
    {
        let x = 1;
        a.set(&x);
    }
    println!("{}", b.get());
}
