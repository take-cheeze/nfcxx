// rustc: ok
// nfcxx: ok
// An enum built and matched in each iteration of a loop.
enum E { A(Vec<i32>), B(i32) }
fn main() {
let mut t = 0; for i in 0..3 { let e = if i == 1 { E::A(Vec::new()) } else { E::B(i) }; t += match e { E::A(v) => v.len() as i32, E::B(n) => n }; } println!("{}", t);
}
