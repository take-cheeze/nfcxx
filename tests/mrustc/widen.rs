#[inline(never)]
fn widen(a: &[i8; 2], b: &[i16; 2], c: &[i32; 2], d: &[u32; 2], i: usize) -> i64 {
    a[i] as i64 + b[i] as i64 + c[i] as i64 + d[i] as i64
}

fn main() {
    for i in 0..2 {
        println!(
            "{}",
            widen(
                &[-128, 127],
                &[-32768, 32767],
                &[-2147483648, 2147483647],
                &[4294967295, 0],
                i
            )
        );
    }
}
