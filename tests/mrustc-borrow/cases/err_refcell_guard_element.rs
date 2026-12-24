// rustc: E0597
// nfcxx: error
// A borrow through a guard ends with the guard.
use std::cell::RefCell;
fn main() {
    let c = RefCell::new(vec![1]);
    let r: &i32;
    {
        let g = c.borrow();
        r = &g[0];
    }
    println!("{}", r);
}
