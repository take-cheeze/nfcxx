// rustc: E0502
// nfcxx: error
// The Vec is changed while the element found in it is still used.
#![allow(warnings)]
use std::collections::*;
fn f(v:&Vec<String>)->Option<&String>{v.first()} fn main(){let mut v=vec![String::from("a")];let r=f(&v);v.push(String::new());println!("{}",r.is_some());}
