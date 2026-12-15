// Shared input for the native driver, Relax and rustc. Keep output observable.
use std::hint::black_box;
use std::io::{self, Write};
use std::time::Instant;

#[inline(never)]
fn mix(mut x: u64, n: usize) -> u64 {
    for _ in 0..n {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
    }
    x
}

#[inline(never)]
fn scan(data: &[u32], rounds: usize) -> u64 {
    let mut total = 0u64;
    for i in 0..rounds {
        for &x in data {
            total += ((x ^ i as u32) & 1023) as u64;
        }
    }
    total
}

#[inline(never)]
fn float(mut x: f64, n: usize) -> u64 {
    for _ in 0..n {
        x = 3.75 * x * (1.0 - x);
    }
    x.to_bits()
}

fn main() {
    println!("ready");
    io::stdout().flush().unwrap();
    let data: Vec<u32> = (0..4096).map(|i| (i * 97 + 3) as u32).collect();
    for _ in 0..7 {
        let t = Instant::now();
        let a = mix(black_box(12345), black_box(5_000_000));
        let ta = t.elapsed().as_nanos();
        let t = Instant::now();
        let b = scan(black_box(&data), black_box(1024));
        let tb = t.elapsed().as_nanos();
        let t = Instant::now();
        let c = float(black_box(0.33), black_box(3_000_000));
        let tc = t.elapsed().as_nanos();
        println!("{} {} {} {} {} {}", a, b, c, ta, tb, tc);
    }
}
