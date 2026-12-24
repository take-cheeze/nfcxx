// rustc: E0506
// nfcxx: error
// A reference in one of several variants, returned by a function, is still live at the write.
#![allow(warnings)]
enum E<'a> { A(&'a i32), B(&'a i32, i32), N }
fn val(e: &E) -> i32 { match e { E::A(r) => **r, E::B(r, k) => **r + *k, E::N => 0 } }
fn mk<'a>(x: &'a i32, k: i32) -> E<'a> { if k == 0 { E::A(x) } else if k == 1 { E::B(x, k) } else { E::N } }
fn main() { let mut x = 1; let e = mk(&x, 1); x = 5; println!("{}", val(&e)); }
