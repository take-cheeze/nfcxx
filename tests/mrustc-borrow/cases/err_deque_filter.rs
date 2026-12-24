// rustc: E0502
// nfcxx: error
// The VecDeque is changed while a filter over it lives.
#![allow(warnings)]
use std::collections::VecDeque;
fn main(){ let mut q: VecDeque<i32> = VecDeque::new(); q.push_back(1); let f = q.iter().filter(|x| **x > 0); q.push_back(2); println!("{}", f.count()); }
