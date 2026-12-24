// rustc: E0506
// nfcxx: error
// An enum assigned while a reference into its payload is live.
enum E { A(Vec<i32>), B(i32) }
fn main() {
let w: Vec<i32> = Vec::new(); let mut e = E::A(Vec::new()); let r = match &e { E::A(v) => v, E::B(_) => &w }; e = E::B(3); println!("{}", r.len()); if let E::B(n) = &e { println!("{}", *n); }
}
