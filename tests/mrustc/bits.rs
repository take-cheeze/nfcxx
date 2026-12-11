// Bit intrinsics (rotate, bswap, bitreverse), overlapping copies, write_bytes, volatile access and raw_eq; a slice
// pattern (constant indices into a slice) and nested arrays.
use std::hint::black_box;

#[inline(never)]
fn pat(s: &mut [u32]) -> u32 {
    if let [a, b, rest @ ..] = s {
        *b += 10;
        *a + *b + rest.len() as u32
    } else {
        0
    }
}

// An array's IntoIter folds through a struct with an unsized last field (PolymorphicIter<[T]>).
fn owned<I: IntoIterator<Item = S>, S: AsRef<str>>(p: I) -> Vec<String> {
    p.into_iter().map(|s| s.as_ref().to_string()).collect()
}

fn main() {
    let x: u32 = black_box(0x1234_5678);
    let y: u64 = black_box(0x0123_4567_89ab_cdef);
    let z: i16 = black_box(-2);
    let one: u8 = black_box(1);
    println!("{:x} {:x} {:x} {:x}", x.rotate_left(8), x.rotate_right(4), y.rotate_left(60), (z as u16).rotate_left(3));
    println!("{:x} {:x} {:x} {:x}", x.swap_bytes(), y.swap_bytes(), z.swap_bytes(), 0xabu8.swap_bytes());
    println!("{:x} {:x} {:x}", x.reverse_bits(), y.reverse_bits(), one.reverse_bits());
    let mut v = [1u8, 2, 3, 4, 5, 6, 7, 8];
    v.copy_within(0..6, 2);
    println!("{:?}", v);
    let n = black_box(3usize);
    unsafe { std::ptr::write_bytes(v.as_mut_ptr().add(1), 0x7f, n) };
    println!("{:?}", v);
    let mut w = [0u32; 4];
    unsafe { std::ptr::write_bytes(w.as_mut_ptr(), 0, black_box(2)) };
    unsafe { std::ptr::write_volatile(&mut w[3], 9) };
    println!("{:?} {}", w, unsafe { std::ptr::read_volatile(&w[3]) });
    let a = [1u8, 2, 3];
    let b = [1u8, 2, black_box(3)];
    let c = [1u8, 2, black_box(4)];
    println!("{} {}", a == b, a == c);
    let mut s = [1u32, 2, 3, 4];
    let m = [[1u8, 2], [3, 4], [5, black_box(6)]];
    println!("{} {:?} {:?}", pat(&mut s[1..]), s, m[2]);
    // TypeId: the address of mrustc's __typeid_ object of each type.
    let any: Vec<Box<dyn std::any::Any>> = vec![Box::new(5u32), Box::new(String::from("x"))];
    println!("{} {} {} {}", any[0].is::<u32>(), any[0].is::<i32>(), any[1].is::<String>(), any[1].downcast_ref::<String>().unwrap());
    println!("{:?} {:?}", owned(black_box(["ab"])), owned(["x", "yz", "w"]));
}
