fn main() {
    let mut x = 0u64;
    for i in 0..20_000_000u64 { x = x.wrapping_add(i % 100_000); }
    println!("{}", x);
}
