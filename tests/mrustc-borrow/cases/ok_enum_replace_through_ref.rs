// rustc: ok
// nfcxx: ok
// An enum assigned another variant through a `&mut`.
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
    let mut e = E::C;
    let r = &mut e;
    *r = E::B(Box::new(4));
    if let E::B(b) = &e {
        println!("{}", b);
    }
}
