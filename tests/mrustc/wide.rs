// 128-bit arithmetic and bit operations, three-way comparison, raw slice pointers passed by value, float min/max
// and constants.
use std::cmp::Ordering;

#[inline(never)]
fn order(a: usize, b: usize) -> u32 {
    match a.cmp(&b) {
        Ordering::Less => 1,
        Ordering::Equal => 2,
        Ordering::Greater => 3,
    }
}

#[inline(never)]
fn first(p: *const [u8]) -> u8 {
    unsafe { *(p as *const u8) }
}

fn main() {
    let a: u128 = 0x1234_5678_9abc_def0_1122_3344_5566_7788;
    let b: u128 = 0xffff_ffff_ffff_ffff;
    println!("{} {} {}", a / b, a % b, a.wrapping_mul(b));
    // Through a call: mrustc folds a constant (c >> 100) << 3 wrongly.
    let c: i128 = std::hint::black_box(-170141183460469231731687303715884105727);
    println!("{} {} {}", c / 7, c % 7, (c >> 100) << 3);
    println!("{:?} {:?}", a.checked_mul(b), (u128::MAX).overflowing_sub(a));
    println!("{:?} {:?}", c.checked_sub(5), c.checked_mul(-1));
    println!("{} {} {}", !a, -c, !c);
    let r = std::hint::black_box(37u32);
    println!("{:x} {:x} {:x} {:x}", a.rotate_left(r), a.rotate_right(r), a.swap_bytes(), a.reverse_bits());
    println!("{:x} {:x}", a.rotate_left(r * 0), c.rotate_left(r + 64));
    let (f, g) = std::hint::black_box((1.5f64, -2.0f64));
    println!("{} {} {} {} {}", f.min(g), f.max(g), f.copysign(g), f64::INFINITY > f, f64::NAN.is_nan());
    println!("{} {} {}", order(1, 2), order(2, 2), order(3, 2));
    println!("{:?} {}", (-1i32).cmp(&5), "abcdef".contains("cd"));
    let mut v: Vec<u8> = Vec::new();
    v.extend_from_slice(b"hello");
    println!("{:?} {}", v, first(&v[1..] as *const [u8]));
}
