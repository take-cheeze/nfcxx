// rustc: E0597
// nfcxx: error
// The map's drop uses the guards in it, after their cell.
use std::cell::RefCell;
use std::collections::HashMap;
fn main() {
    let mut o = HashMap::new();
    let c = RefCell::new(String::new());
    o.insert(1, c.borrow());
}
