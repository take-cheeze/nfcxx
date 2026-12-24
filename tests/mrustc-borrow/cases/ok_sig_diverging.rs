// rustc: ok
// nfcxx: ok
// A body that never returns breaks no signature, whatever sources its summary lists.
fn p(_a: &i32) -> &'static i32 { loop {} }
fn main() { let x = 1; if x > 2 { println!("{}", *p(&x)); } }
