#[inline(never)]
fn dispatch(n: u64, seed: u64) -> u64 {
    let mut c = |x: u64| x.wrapping_add(seed).rotate_left(5);
    let f: &mut dyn FnMut(u64) -> u64 = &mut c;
    let mut x = 0;
    for _ in 0..n {
        x = f(x);
    }
    x
}

#[inline(never)]
fn apply(n: u64, f: &mut dyn FnMut(u64) -> u64) -> u64 {
    let mut x = 0;
    for _ in 0..n {
        x = f(x);
    }
    x
}

#[inline(never)]
fn fold(n: u64) -> u64 {
    let mut v = 11u64;
    for &b in n.to_le_bytes().iter() {
        v = (v ^ b as u64).wrapping_mul(7);
    }
    v
}

fn main() {
    println!("{} {}", dispatch(0, 17), dispatch(2000, 17));
    let k = 3u64;
    let a = apply(5, &mut |x| x.wrapping_add(k));
    let b = apply(5, &mut |x| x.wrapping_sub(k));
    println!("{} {}", a, b);
    println!("{} {}", fold(0), fold(0xfedcba9876543210));
}
