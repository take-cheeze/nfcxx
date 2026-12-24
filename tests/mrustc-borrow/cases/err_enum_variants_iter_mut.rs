// rustc: E0597
// nfcxx: error
// References stored through iter_mut into the variants.
#![allow(warnings)]
enum E<'a> { A(&'a i32), B(&'a i32, i32), N }
fn val(e: &E) -> i32 { match e { E::A(r) => **r, E::B(r, k) => **r + *k, E::N => 0 } }
fn main() { let x = 1; let mut v = vec![E::A(&x), E::N]; { let y = 3; for e in v.iter_mut() { *e = E::B(&y, 1); } } println!("{}", val(&v[0])); }
