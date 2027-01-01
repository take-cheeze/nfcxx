// rustc: E0515
// nfcxx: error
fn keep<'a>() -> &'a [u32] { let a: [u32; 0] = []; &a }
fn main() { println!("{}", keep().len()); }
