use std::collections::HashMap;
fn main() {
    let mut m = HashMap::new();
    for i in 0..1000u32 {
        m.insert(format!("k{}", i), i * i);
    }
    let sum: u64 = m.values().map(|v| *v as u64).sum();
    // Exercise both arms of entry().or_insert() and the returned reference.
    let mut counts = HashMap::new();
    for key in [3u64, 5, 3, 3, 5] {
        *counts.entry(key).or_insert(10u64) += key;
    }
    assert_eq!(counts.len(), 2);
    assert_eq!(counts[&3], 19);
    assert_eq!(counts[&5], 20);
    println!("{} {} {:?}", m.len(), sum, m.get("k31"));
}
