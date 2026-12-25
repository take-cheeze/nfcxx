// rustc: ok
// nfcxx: ok
// A Box<[T]> is indexed, borrowed and iterated in place.
fn main() {
    let mut b: Box<[i32]> = vec![1, 2, 3].into_boxed_slice();
    b[0] = 5;
    let r = &b[1];
    println!("{} {}", r, b[2]);
    for x in b.iter() {
        println!("{}", x);
    }
    let n = b.len();
    println!("{}", n);
}
