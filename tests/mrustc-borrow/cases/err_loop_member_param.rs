// rustc: E0499
// nfcxx: error
// diag: loan-already-active
// The loop makes `&mut *t` again while *w holds it.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct W<'a> {
    r: &'a mut S,
    n: i32,
}
fn f<'a>(w: &mut W<'a>, t: &'a mut S) {
    for i in 0..3 {
        w.r = &mut *t;
    }
}
fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 5, y: 6 };
    let mut w = W { r: &mut s, n: 0 };
    f(&mut w, &mut t);
    println!("{}", w.n);
}
