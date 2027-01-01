// A function outside the subset (it takes a slice) is left out with its callers; the others are written.
fn element(v: &[u32], i: usize) -> u32 {
    v[i]
}

fn caller(i: usize) -> u32 {
    let a = [1u32, 2, 3];
    element(&a, i) + 1
}

fn plain(x: u32) -> u32 {
    x.wrapping_mul(3)
}

fn main() {
    println!("{} {}", caller(1), plain(2));
}
