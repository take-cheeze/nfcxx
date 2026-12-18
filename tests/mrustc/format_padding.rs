fn main() {
    for n in [0u64, 10, 1000, u64::MAX] {
        let key = format!("key-{}", n);
        let hex = format!("{:#020x}", n);
        assert_eq!(hex.len(), 20);
        assert!(hex.starts_with("0x"));
        println!("{} {}", key, hex);
    }
}
