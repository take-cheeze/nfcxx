// rustc: ok
// nfcxx: ok
// The library's own impls for a program's type are not taken for the program's.
#![allow(warnings)]
#[derive(Clone, Copy)] struct L(i32);
fn main() { let mut v: Vec<L> = Vec::new(); v.extend(vec![L(1), L(2)]); let w: Vec<L> = v.iter().map(|x| L(x.0 + 1)).collect(); let b: Box<L> = Box::from(L(3)); println!("{} {} {}", v.len(), w.len(), b.0); }
