// rustc: ok
// nfcxx: ok
// The drop of a Vec<&T> in an enum uses no reference.
#![allow(warnings)]
enum E {
    A(Vec<i32>, String),
    B(Box<i32>),
    C,
}
struct H {
    e: E,
    n: i32,
}
struct G<'a>(&'a i32);
impl<'a> Drop for G<'a> {
    fn drop(&mut self) {
        println!("{}", self.0);
    }
}
enum L<'a> {
    P(G<'a>),
    Q,
}
enum N<'a> {
    P(Vec<&'a i32>),
    Q,
}
fn main() {
    let mut x = 1;
    let mut v = Vec::new();
    v.push(&x);
    let l = N::P(v);
    x = 2;
    println!("{}", x);
}
