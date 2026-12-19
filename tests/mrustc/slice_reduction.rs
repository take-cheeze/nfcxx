#[inline(never)]
fn reduce(slice: &[u64], seed: u64) -> u64 {
    let mut total = seed;
    for &item in slice {
        total += item;
    }
    total
}

fn main() {
    let mut data = Vec::new();
    for n in 0..=97u64 {
        let actual = reduce(&data, 100);
        assert_eq!(actual, 100 + n * (n + 1) / 2);
        data.push(n + 1);
    }
    println!("ok");
}
