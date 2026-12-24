// rustc: ok
// nfcxx: ok
// Dropping a struct with a Vec<&i32> field uses no reference.
#![allow(warnings)]
struct G<'a> {
    v: Vec<&'a i32>,
    n: i32,
}
fn main() {
    let mut x = 1;
    let mut g = G {
        v: Vec::new(),
        n: 0,
    };
    g.v.push(&x);
    println!("{}", g.v.len());
    x = 2;
    println!("{}", x);
}
