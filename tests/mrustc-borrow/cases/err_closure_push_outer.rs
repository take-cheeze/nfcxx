// rustc: E0597
// nfcxx: error
// The closure of for_each stores the items in a Vec outside.
#![allow(warnings)]
fn main() { let mut out: Vec<&i32> = Vec::new(); { let v = vec![1, 2]; v.iter().for_each(|x| out.push(x)); } println!("{}", out.len()); }
