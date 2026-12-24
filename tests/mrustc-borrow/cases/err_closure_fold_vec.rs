// rustc: E0597
// nfcxx: error
// A fold whose value collects the items.
#![allow(warnings)]
fn main() { let mut acc: Vec<&i32> = Vec::new(); { let v = vec![1]; acc = v.iter().fold(acc, |mut a, x| { a.push(x); a }); } println!("{}", acc.len()); }
