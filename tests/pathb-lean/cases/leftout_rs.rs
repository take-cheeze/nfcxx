// A function outside the subset (it takes a str) is left out with its callers; the others are written.
fn element(v: &str, i: u32) -> u32 {
    i
}

fn caller(i: u32) -> u32 {
    element("abc", i) + 1
}

fn plain(x: u32) -> u32 {
    x.wrapping_mul(3)
}

fn main() {
    println!("{} {}", caller(1), plain(2));
}
