// rustc: ok
// nfcxx: ok
// The same for a closure that captured the RefCell by reference.
#![allow(warnings)]
use std::cell::RefCell;
fn main(){ let r=RefCell::new(vec![1]); let f = || r.borrow_mut().push(2); f(); f(); println!("{}", r.borrow().len()); }
