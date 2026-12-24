// rustc: E0597
// nfcxx: error
// A value dropped after a local that needs no drop but that it refers to.
struct D<'a>(&'a i32);
impl<'a> Drop for D<'a> {
    fn drop(&mut self) {
        println!("{}", self.0);
    }
}
fn main() {
    let mut it = Vec::new();
    let x = 1;
    it.push(D(&x));
}
