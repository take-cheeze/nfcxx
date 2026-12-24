// rustc: ok
// nfcxx: ok
// A Vec assigned through a `&mut` to the variable that owns it.
#![allow(warnings)]
enum E {
    A(Vec<i32>, String),
    B(Box<i32>),
    C,
}
struct P {
    a: Vec<i32>,
    b: Vec<i32>,
}
fn c() -> bool {
    std::env::args().len() > 1
}
fn main() {
    let mut v = Vec::new();
    let r = &mut v;
    *r = Vec::new();
    r.push(1);
    println!("{}", v.len());
}
