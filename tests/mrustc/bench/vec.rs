fn main() {
    let mut values = Vec::new();
    for i in 0..2_000_000u64 {
        values.push(i);
    }
    let mut sum = 0u64;
    for &v in &values {
        sum += v;
    }
    println!("{}", sum);
}
