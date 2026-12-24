// rustc: ok
// nfcxx: ok
// A function that returns an Option<Vec>: matched, then dropped.
#![allow(warnings)]
fn mk(k: bool) -> Option<Vec<i32>> {
    if k {
        Some(Vec::new())
    } else {
        None
    }
}
fn main() {
    let o = mk(true);
    let r = match &o {
        Some(v) => v.len(),
        None => 7,
    };
    drop(o);
    println!("{}", r);
}
