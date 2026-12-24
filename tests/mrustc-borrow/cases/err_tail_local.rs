// rustc: E0597
// nfcxx: error
// A block's value borrows a local of the block.
fn main() { let p = { let t = 5; &t }; println!("{}", p); }
