use std::collections::HashMap;
use std::hash::{BuildHasherDefault, Hasher};

#[derive(Default)]
struct Fnv(u64);
impl Hasher for Fnv {
    fn finish(&self) -> u64 { self.0 }
    fn write(&mut self, bytes: &[u8]) {
        for &b in bytes { self.0 = (self.0 ^ b as u64).wrapping_mul(0x100000001b3); }
    }
}

fn main() {
    let mut m: HashMap<u64, u64, BuildHasherDefault<Fnv>> = HashMap::default();
    for i in 0..2_000_000u64 {
        let k = i % 100_000;
        *m.entry(k).or_insert(0) += i;
    }
    println!("hash {} {}", m.len(), m[&1234]);
}
