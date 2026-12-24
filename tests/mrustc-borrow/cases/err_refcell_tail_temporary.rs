// rustc: E0597
// nfcxx: ok
// The guard in a tail expression lives until after the locals before the 2024 edition. mrustc drops it first.
use std::cell::RefCell;
fn f() -> usize {
    let c = RefCell::new(vec![1]);
    c.borrow().len()
}
fn main() {
    println!("{}", f());
}
