// rustc: E0506
// nfcxx: error
// An element of a Box<[T]> is borrowed over a write to another one.
fn main() {
    let mut b: Box<[i32]> = vec![1, 2, 3].into_boxed_slice();
    let r = &b[1];
    b[0] = 5;
    println!("{}", r);
}
