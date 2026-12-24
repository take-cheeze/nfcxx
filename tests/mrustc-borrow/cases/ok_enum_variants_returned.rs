// rustc: ok
// nfcxx: ok
// References in several variants, returned by a function.
#![allow(warnings)]
enum E<'a> { A(&'a i32), B(&'a i32, i32), N }
fn val(e: &E) -> i32 { match e { E::A(r) => **r, E::B(r, k) => **r + *k, E::N => 0 } }
fn mk<'a>(x: &'a i32, k: i32) -> E<'a> { if k == 0 { E::A(x) } else if k == 1 { E::B(x, k) } else { E::N } }
fn main() { let x = 1; let e = mk(&x, 1); println!("{}", val(&e)); }
