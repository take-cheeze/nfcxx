// rustc: ok
// nfcxx: ok
// Payloads moved out of an enum inside an enum: the rest is dropped at the end.
#![allow(warnings)]
enum E {
    A(Vec<i32>, String),
    B(Box<i32>),
    C,
}
enum O {
    P(E, String),
    Q,
}
fn one(e: E) -> usize {
    match e {
        E::A(v, _) => v.len(),
        E::B(_) => 1,
        E::C => 0,
    }
}
fn two(o: O) -> usize {
    match o {
        O::P(E::A(v, _), _) => v.len(),
        O::P(_, s) => s.len(),
        O::Q => 0,
    }
}
fn main() {
    println!(
        "{}",
        one(E::A(Vec::new(), String::new())) + two(O::P(E::C, String::new()))
    );
}
