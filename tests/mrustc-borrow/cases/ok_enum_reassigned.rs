// rustc: ok
// nfcxx: ok
// An enum moved from and assigned another variant in a loop.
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
    let mut n = 1;
    let mut e = E::B(Box::new(1));
    if n > 0 {
        let f = e;
        e = E::A(Vec::new(), String::new());
    }
    while n < 4 {
        n += 1;
        if let E::A(v, _) = e {
            e = E::B(Box::new(n));
        } else {
            e = E::C;
        }
    }
    println!("{}", n);
}
