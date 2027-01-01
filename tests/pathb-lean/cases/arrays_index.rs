// Arrays of fixed size: an index out of range panics.
fn pick(k: usize) -> u32 {
    let mut a = [1u32, 2, 3, 4];
    a[2] = 10;
    a[k] += 1;
    a[0] + a[k] * 100
}

fn main() {
    println!("{}", pick(0));
    println!("{}", pick(2));
    println!("{}", pick(3));
}
