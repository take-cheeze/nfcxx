// rustc: ok
// nfcxx: ok
// The same for an Rc<RefCell<..>> in a for_each.
#![allow(warnings)]
use std::rc::Rc; use std::cell::RefCell;
fn main(){ let r=Rc::new(RefCell::new(vec![1])); let q=r.clone(); (0..3).for_each(|i| q.borrow_mut().push(i)); println!("{}", r.borrow().len()); }
