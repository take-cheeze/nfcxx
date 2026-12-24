// rustc: ok
// nfcxx: ok
// Match arms with a guard move different payloads out of an enum.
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
    let e = if n > 0 {
        E::A(Vec::new(), String::new())
    } else {
        E::C
    };
    match e {
        E::A(v, s) if n > 3 => n = 2,
        E::A(_, s) => n = 4,
        E::B(b) => n = *b,
        E::C => {}
    }
    println!("{}", n);
}
