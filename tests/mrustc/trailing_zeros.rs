// Every possible low bit, including values with other bits set. The
// ordinary intrinsic must still accept zero and count the full width.
use std::num::{NonZeroU64, NonZeroUsize};

#[inline(never)]
fn check(x: u64, expected: u32) {
    assert_eq!(NonZeroU64::new(x).unwrap().trailing_zeros(), expected);
    assert_eq!(
        NonZeroUsize::new(x as usize).unwrap().trailing_zeros(),
        expected
    );
    assert_eq!(x.trailing_zeros(), expected);
    assert_eq!(first_byte(x), expected as usize / 8);
}

#[inline(never)]
fn count(x: u64) -> u32 {
    x.trailing_zeros()
}

fn main() {
    for i in 0..64 {
        check(1u64 << i, i);
        check(u64::MAX << i, i);
    }
    assert_eq!(count(0), 64);
    println!("ok");
}

#[inline(never)]
fn first_byte(x: u64) -> usize {
    NonZeroU64::new(x).unwrap().trailing_zeros() as usize / 8
}
