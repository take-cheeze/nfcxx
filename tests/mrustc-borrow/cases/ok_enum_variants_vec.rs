// rustc: ok
// nfcxx: ok
// A Vec of enums with references in several variants.
#![allow(warnings)]
enum E<'a> { A(&'a i32), B(&'a i32, i32), N }
fn val(e: &E) -> i32 { match e { E::A(r) => **r, E::B(r, k) => **r + *k, E::N => 0 } }
fn main() { let mut x = 1; let y = 2; { let mut v = Vec::new(); v.push(E::A(&x)); v.push(E::B(&y, 1)); v.push(E::N); let mut s = 0; for e in v.iter() { s += val(e); } println!("{} {}", s, v.len()); } x = 3; println!("{}", x); }
