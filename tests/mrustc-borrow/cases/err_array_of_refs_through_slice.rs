// rustc: E0506
// nfcxx: error
// A reference stored in an array through a slice of it.
fn main() {
    let x = 1;
    let mut y = 2;
    let mut a = [&x, &x];
    {
        let s: &mut [&i32] = &mut a;
        s[1] = &y;
    }
    y = 3;
    println!("{} {}", a[0], y);
}
