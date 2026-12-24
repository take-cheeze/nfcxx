// rustc: E0505
// nfcxx: error
// A borrow of the value through the Rc that is dropped.
use std::rc::Rc;
fn main() {
    let a = Rc::new(String::from("x"));
    let r: &String = &*a;
    drop(a);
    println!("{}", r);
}
