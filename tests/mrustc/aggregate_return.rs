enum E {
    Empty,
    Values(u64, u64, u64, u64),
}
#[inline(never)]
fn build(x: u64) -> E {
    if x == 0 {
        return E::Empty;
    }
    E::Values(x, x + 1, x + 2, x + 3)
}
fn main() {
    let mut n = 0;
    for i in 0..1_000_000u64 {
        if let E::Values(a, b, c, d) = build(i) {
            n += a + b + c + d;
        }
    }
    println!("{}", n);
}
