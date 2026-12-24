// rustc: E0505
// nfcxx: error
// A guard that a method returned is held over the owner's drop.
use std::cell::{Ref, RefCell};
struct S {
    c: RefCell<Vec<i32>>,
}
impl S {
    fn g(&self) -> Ref<Vec<i32>> {
        self.c.borrow()
    }
}
fn main() {
    let s = S {
        c: RefCell::new(vec![1]),
    };
    let g = s.g();
    drop(s);
    println!("{}", g.len());
}
