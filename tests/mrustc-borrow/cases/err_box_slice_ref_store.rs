// rustc: E0506
// nfcxx: error
// A reference stored in a Box<[&T]> keeps its referent borrowed.
fn main() {
    let x = 1;
    let mut y = 2;
    let mut b: Box<[&i32]> = vec![&x, &x].into_boxed_slice();
    b[1] = &y;
    y = 5;
    println!("{} {}", b[0], y);
}
