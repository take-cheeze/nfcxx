// rustc: E0597
// nfcxx: error
// diag: inactive-loan
// The mutable reborrow cannot outlive its RefMut guard.
use std::cell::RefCell;
fn main() {
    let c = RefCell::new(1);
    let x: &mut i32;
    {
        let mut g = c.borrow_mut();
        x = &mut *g;
    }
    *x = 2;
}
