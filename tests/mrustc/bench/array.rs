#[inline(never)]
fn indexed(x: u64) -> u64 {
    let a = [x, x + 1, x + 2, x + 3];
    a[(x % 4) as usize]
}

fn main() {
    let mut sum = 0u64;
    for i in 0..10_000_000u64 {
        sum += indexed(i);
    }
    println!("{}", sum);
}
