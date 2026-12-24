// rustc: ok
// nfcxx: ok
// mem::take of a Vec.
#![allow(warnings)]

fn main() {
    let mut v: Vec<i32> = Vec::new();
    v.push(1);
    let u = std::mem::take(&mut v);
    println!("{}", u.len() + v.len());
}
