// rustc: ok
// nfcxx: ok
// A RefCell behind a closure's or a struct's shared reference is written: for the caller that is a read.
#![allow(warnings)]
use std::cell::RefCell;
struct H<'a>{ c: &'a RefCell<Vec<i32>> }
fn go(h: &H) { h.c.borrow_mut().push(1); }
fn main(){ let r=RefCell::new(vec![1]); go(&H{c:&r}); println!("{}", r.borrow().len()); }
