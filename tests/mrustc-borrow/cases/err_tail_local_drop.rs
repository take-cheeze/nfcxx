// rustc: E0713
// nfcxx: error
// The same, with a value that has an `impl Drop`.
struct D(i32); impl Drop for D { fn drop(&mut self) { println!("d"); } }
fn main() { let n = { let t = D(1); let q = &t; q.0 }; println!("after {}", n); let r = { let t = D(2); &t.0 }; println!("{}", r); }
