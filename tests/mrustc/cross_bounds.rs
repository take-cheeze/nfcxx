#[inline(never)]
fn decode(x: usize) -> usize {
    if x < 128 {
        assert!(x < 256);
        (x & 255) + 3
    } else {
        x
    }
}
fn main() {
    let mut total = 0;
    for i in 0..2_000_000usize {
        total += decode(i % 256);
    }
    println!("{}", total);
}
