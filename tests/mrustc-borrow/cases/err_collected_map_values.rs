// rustc: E0502
// nfcxx: error
// The map is cleared while the collected references to its values live.
#![allow(warnings)]
use std::collections::*;
fn f(m:&BTreeMap<i32,String>)->Vec<&String>{m.values().collect()} fn main(){let mut m=BTreeMap::new();m.insert(1,String::new());let r=f(&m);m.clear();println!("{}",r.len());}
