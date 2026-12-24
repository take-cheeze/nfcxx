// rustc: ok
// nfcxx: ok
// Two fields of a struct moved out under different conditions, in a loop.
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
    while n < 5 {
        let p = P {
            a: Vec::new(),
            b: Vec::new(),
        };
        if n > 1 {
            let q = p.a;
            n += 1;
        }
        if n < 3 {
            let q = p.b;
            n += 2;
        }
    }
    println!("{}", n);
}
