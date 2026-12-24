// rustc: ok
// nfcxx: ok
// Another variant ends what the enum borrowed.
#![allow(warnings)]
enum E<'a> { A(&'a i32), B(&'a i32, i32), N }
fn val(e: &E) -> i32 { match e { E::A(r) => **r, E::B(r, k) => **r + *k, E::N => 0 } }
fn main() { let mut x = 1; let y = 2; let mut e = E::A(&x); println!("{}", val(&e)); e = E::B(&y, 1); x = 3; println!("{} {}", val(&e), x); }
