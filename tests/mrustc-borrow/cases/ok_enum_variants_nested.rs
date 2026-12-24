// rustc: ok
// nfcxx: ok
// Enums with references in several variants inside each other, iterated by reference.
#![allow(warnings)]
enum E<'a> { A(&'a i32), B(&'a i32, i32), N }
fn val(e: &E) -> i32 { match e { E::A(r) => **r, E::B(r, k) => **r + *k, E::N => 0 } }
enum O<'a> { P(E<'a>), Q(&'a str) }
fn v2(o: &O) -> i32 { match o { O::P(e) => val(e), O::Q(s) => s.len() as i32 } }
fn main() { let mut x = 1; { let v = vec![O::P(E::B(&x, 2)), O::Q("abc")]; for o in &v { println!("{}", v2(o)); } } x = 2; println!("{}", x); }
