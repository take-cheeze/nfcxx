// A loop over two mutable locals: the sum 1 + 2 + ... + n, wrapping at 2^32.
fn sum_to(n: u32) -> u32 {
    let mut s: u32 = 0;
    let mut i: u32 = 0;
    while i < n {
        i = i.wrapping_add(1);
        s = s.wrapping_add(i);
    }
    s
}

fn main() {
    println!("{}", sum_to(0));
    println!("{}", sum_to(10));
    println!("{}", sum_to(100000));
}
