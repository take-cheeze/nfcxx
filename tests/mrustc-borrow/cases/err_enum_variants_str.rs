// rustc: E0506
// nfcxx: error
// Variants with a &str and other references, returned by a function.
#![allow(warnings)]
struct T(i32);
enum F<'a> { A(&'a i32), S(&'a str, i32), V(Vec<&'a T>), N }
fn val(e: &F) -> i32 { match e { F::A(r) => **r, F::S(s, k) => s.len() as i32 + *k, F::V(v) => v[0].0, F::N => 0 } }
fn mk<'a>(t: &'a T, k: bool) -> F<'a> { if k { F::V(vec![t]) } else { F::A(&t.0) } }
fn main() { let mut t = T(4); let f = mk(&t, true); t.0 = 5; println!("{}", val(&f)); }
