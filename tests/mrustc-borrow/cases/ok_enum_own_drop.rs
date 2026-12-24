// rustc: ok
// nfcxx: ok
// An enum with an `impl Drop` of its own, assigned in a loop.
#![allow(warnings)]
enum E<'a> {
    A(Vec<i32>, i32),
    R(&'a i32),
    C,
}
impl<'a> Drop for E<'a> {
    fn drop(&mut self) {
        match self {
            E::A(v, n) => println!("{} {}", v.len(), n),
            E::R(r) => println!("{}", r),
            E::C => {}
        }
    }
}
enum F {
    A(Vec<i32>),
    C,
}
impl Drop for F {
    fn drop(&mut self) {
        if let F::A(v) = self {
            v.push(1);
            println!("{}", v.len());
        }
    }
}
struct H {
    f: F,
    n: i32,
}
fn main() {
    let mut f = F::C;
    for i in 0..3 {
        f = F::A(Vec::new());
    }
    if let F::A(v) = &mut f {
        v.push(1);
    }
}
