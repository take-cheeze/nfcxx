use std::sync::atomic::{AtomicPtr, Ordering::SeqCst};

fn main() {
    let mut values = [4u32, 7, 11];
    let base = values.as_mut_ptr();
    let cursor = AtomicPtr::new(base);
    // Element offsets scale by size_of::<u32>(), byte offsets do not.
    assert_eq!(cursor.fetch_ptr_add(2, SeqCst), base);
    assert_eq!(cursor.fetch_byte_sub(4, SeqCst), base.wrapping_add(2));
    let middle = base.wrapping_add(1);
    assert_eq!(cursor.fetch_or(1, SeqCst), middle);
    assert_eq!(cursor.fetch_and(!1, SeqCst).addr(), middle.addr() | 1);
    assert_eq!(cursor.load(SeqCst), middle);
    println!("ok");
}
