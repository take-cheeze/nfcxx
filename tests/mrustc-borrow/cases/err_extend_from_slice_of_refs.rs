// rustc: E0506
// nfcxx: error
// The vector holds what the array's references refer to.
fn main() {
    let x = 1;
    let mut y = 2;
    let mut v: Vec<&i32> = Vec::new();
    v.extend_from_slice(&[&x, &y]);
    y = 5;
    println!("{} {}", v[0], y);
}
