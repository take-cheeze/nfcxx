struct State(u64);

impl State {
    fn absorb(&mut self, data: &[u8]) {
        for &byte in data {
            self.0 = (self.0 ^ byte as u64).wrapping_mul(0xffff_ffff_ffff_ffc5);
        }
    }
}

#[inline(never)]
fn bounded(x: u64) -> u64 {
    let mut state = State(43);
    state.absorb(&(x % 65537).to_le_bytes());
    state.0
}

#[inline(never)]
fn full(x: u64) -> u64 {
    let mut state = State(43);
    state.absorb(&x.to_le_bytes());
    state.0
}

fn main() {
    for x in [0, 1, 255, 256, 65535, 65536, 65537, u64::MAX] {
        assert_eq!(bounded(x), full(x % 65537));
    }
    println!("{} {}", bounded(65536), full(u64::MAX));
}
