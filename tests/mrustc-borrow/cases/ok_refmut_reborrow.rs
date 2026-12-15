// rustc: ok
// nfcxx: ok
use std::cell::RefCell;
fn main() {
    let cell = RefCell::new(1);
    let mut guard = cell.borrow_mut();
    let x = &mut *guard;
    *x += 1;
    *guard += 1;
}
