// A function outside the subset (it indexes an array) is left out with its callers; the others are written.
fn element(i: usize) -> u32 {
    let a = [1u32, 2, 3];
    a[i]
}

fn caller(i: usize) -> u32 {
    element(i) + 1
}

fn plain(x: u32) -> u32 {
    x.wrapping_mul(3)
}

fn main() {
    println!("{} {}", caller(1), plain(2));
}
