// rustc: ok
// nfcxx: ok
// A Vec moved on one branch and assigned again there.
fn t(v: Vec<i32>) -> usize { v.len() }
fn f(a: bool) -> usize { let mut v: Vec<i32> = Vec::new(); if a { t(v); v = Vec::new(); } v.len() }
fn main() {
println!("{}", f(true));
}
