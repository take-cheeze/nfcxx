// rustc: ok
// nfcxx: ok
// A Vec keeps the shared loan of every round.
#![allow(warnings)]
fn main() {
    let x = 1;
    let mut v: Vec<&i32> = Vec::new();
    for i in 0..3 {
        v.push(&x);
    }
    println!("{}", v.len());
}
