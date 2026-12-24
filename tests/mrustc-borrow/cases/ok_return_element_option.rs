// rustc: ok
// nfcxx: ok
// A function that returns a reference to an element, or none, of the parameter that its signature names.
#![allow(warnings)]
use std::collections::*;
fn f<'a,'b>(a:&'a Vec<String>,b:&'b Vec<String>)->Option<&'a String>{if b.len()>0 {a.first()} else {None}} fn main(){let a=vec![String::new()];let mut b=vec![String::new()];let r=f(&a,&b);b.clear();println!("{}",r.is_some());}
