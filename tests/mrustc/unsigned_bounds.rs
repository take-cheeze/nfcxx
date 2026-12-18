#[inline(never)]
fn lookup(x: usize, a: &[u64; 16]) -> u64 {
    let i = x & 15;
    assert!(i < 16);
    a[i]
}
#[inline(never)]
fn narrow(x: u64) -> u64 {
    let tag = (x >> 57) & 127;
    assert!(tag <= 127);
    tag
}
fn main() {
    let a = [7u64; 16];
    let mut sum = 0;
    for n in 0..1_000_000usize {
        sum += lookup(n, &a) + narrow((n as u64).wrapping_mul(0x123456789abcdef));
    }
    println!("{}", sum);
}
