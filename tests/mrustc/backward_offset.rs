#[inline(never)]
fn read_back(end: *const (u64, u64), distance: usize) -> u64 {
    unsafe { (*end.sub(distance)).1 }
}

fn main() {
    let pairs = [(0, 11), (1, 23), (2, 37)];
    let end = unsafe { pairs.as_ptr().add(pairs.len()) };
    for i in 1..=pairs.len() {
        assert_eq!(read_back(end, i), pairs[pairs.len() - i].1);
    }
    println!("ok");
}
