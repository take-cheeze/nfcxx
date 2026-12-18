#[inline(never)]
fn fill(start: u64, end: u64, capacity: usize) -> Vec<u64> {
    let mut out = Vec::with_capacity(capacity);
    out.push(42);
    for i in start..end {
        out.push(i);
    }
    out
}

fn main() {
    for cap in [0, 1, 31, 32, 33, 34, 65, 128] {
        for len in 0..=97u64 {
            let start = u64::MAX - len;
            let out = fill(start, u64::MAX, cap);
            assert_eq!(out.len(), 1 + len as usize);
            assert_eq!(out[0], 42);
            for i in 0..len {
                assert_eq!(out[1 + i as usize], start + i);
            }
        }
    }
    assert_eq!(fill(10, 5, 64).len(), 1);
    println!("ok");
}
