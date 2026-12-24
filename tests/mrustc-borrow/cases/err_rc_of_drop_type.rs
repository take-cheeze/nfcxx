// rustc: E0506
// nfcxx: error
// The last Rc runs the value's drop, which uses its reference.
use std::rc::Rc;
struct D<'a>(&'a i32);
impl<'a> Drop for D<'a> {
    fn drop(&mut self) {
        println!("{}", self.0);
    }
}
fn main() {
    let mut x = 1;
    let _a = Rc::new(D(&x));
    x = 2;
    println!("{}", x);
}
