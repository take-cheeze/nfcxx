// rustc: E0502
// nfcxx: error
// The result may be of either Vec, so neither may be changed.
#![allow(warnings)]
use std::collections::*;
fn f<'a>(a:&'a Vec<String>,b:&'a Vec<String>,c:bool)->Option<&'a String>{if c {a.first()} else {b.first()}} fn main(){let a=vec![String::new()];let mut b=vec![String::new()];let r=f(&a,&b,true);b.clear();println!("{}",r.is_some());}
