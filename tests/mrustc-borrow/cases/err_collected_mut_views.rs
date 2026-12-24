// rustc: E0597
// nfcxx: error
// for_each pushes references into a map that is gone.
#![allow(warnings)]
use std::collections::*;
fn main(){ let mut out: Vec<&mut String> = Vec::new(); { let mut m: HashMap<i32,String> = HashMap::new(); m.iter_mut().for_each(|(k,v)| out.push(v)); } println!("{}", out.len()); }
