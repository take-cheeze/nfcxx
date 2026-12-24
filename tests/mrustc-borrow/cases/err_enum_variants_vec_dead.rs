// rustc: E0597
// nfcxx: error
// A Vec of enums whose variants hold a reference to a local that ends.
#![allow(warnings)]
enum E<'a> { A(&'a i32), B(&'a i32, i32), N }
fn val(e: &E) -> i32 { match e { E::A(r) => **r, E::B(r, k) => **r + *k, E::N => 0 } }
fn main() { let mut v = Vec::new(); { let y = 2; v.push(E::B(&y, 1)); } println!("{}", v.len()); }
