// rustc: ok
// nfcxx: ok
fn count(s: &[u32]) -> usize { s.len() }
fn empty(k: u32) -> u32 { let a: [u32; 0] = []; count(&a) as u32 + k }
fn main() { println!("{}", empty(6)); }
