// rustc: E0502
// nfcxx: error
// What sort_by's closure changes is borrowed.
#![allow(warnings)]
fn main() { let mut v = vec![String::from("a")]; let mut out: Vec<usize> = Vec::new(); let p = &out; v.sort_by(|a, b| { out.push(a.len()); a.cmp(b) }); println!("{}", p.len()); }
