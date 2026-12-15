// Empty, reversed and boundary ranges. A step at the upper bound must not overflow.
use std::hint::black_box;

fn main() {
    let mut sum = 0i64;
    for x in black_box(-3i32)..2 {
        sum += x as i64;
    }
    for _ in black_box(8usize)..2 {
        sum += 100;
    }
    for x in black_box(u64::MAX - 2)..u64::MAX {
        sum += (u64::MAX - x) as i64;
    }
    let values = [2u16, 3, 5, 7];
    for &value in black_box(&values[1..3]) {
        sum += value as i64;
    }
    for &value in black_box(&values[0..0]) {
        sum += value as i64;
    }
    // The iterator remains usable after an early exit.
    let mut it = values.iter();
    for &value in it.by_ref() {
        sum += value as i64;
        break;
    }
    println!("{} {:?}", sum, it.next());
}
