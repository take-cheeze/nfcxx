// rustc: E0506
// nfcxx: error
// A slice reborrow kept across iterations still forbids the write.
fn bad(s: &mut [u32]) -> u32 { let mut t = 0; let mut i = 0; let mut held: &[u32] = &[]; while i < 2 { if i == 1 { s[0] += 1; t += held[0]; } held = &*s; i += 1; } t }
fn main() { let mut a = [1, 2]; println!("{}", bad(&mut a)); }
