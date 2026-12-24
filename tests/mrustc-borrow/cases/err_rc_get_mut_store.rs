// rustc: E0506
// nfcxx: error
// A reference stored through get_mut.
use std::rc::Rc;
fn main() {
    let x = 1;
    let mut y = 2;
    let mut a = Rc::new(&x);
    if let Some(r) = Rc::get_mut(&mut a) {
        *r = &y;
    }
    y = 3;
    println!("{} {}", a, y);
}
