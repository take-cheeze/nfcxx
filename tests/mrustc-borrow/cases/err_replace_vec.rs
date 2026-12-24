// rustc: E0502
// nfcxx: error
// diag: loan-conflict
// mem::replace of a Vec while an element is borrowed.
#![allow(warnings)]
use std::mem;

fn main() {
    let mut v: Vec<i32> = Vec::new();
    v.push(1);
    let r = &v[0];
    let o = mem::replace(&mut v, Vec::new());
    println!("{}", *r + o.len() as i32);
}
