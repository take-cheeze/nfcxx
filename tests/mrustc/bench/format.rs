fn main() {
    let mut bytes = 0usize;
    for i in 0..500_000u64 {
        bytes += format!("key-{}", i).len();
    }
    println!("{}", bytes);
}
