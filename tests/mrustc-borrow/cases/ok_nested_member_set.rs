// rustc: ok
// nfcxx: ok
// A function stores its argument two levels of struct references away.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct W<'a> {
    r: &'a mut S,
    n: i32,
}
struct Q<'a, 'b> {
    w: &'b mut W<'a>,
    k: i32,
}
struct C<'a, 'b> {
    w: &'b W<'a>,
    k: i32,
}
fn f<'a, 'b>(q: &mut Q<'a, 'b>, t: &'a mut S) {
    q.w.r = t;
}
fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 1, y: 2 };
    let mut w = W { r: &mut s, n: 0 };
    let mut q = Q { w: &mut w, k: 1 };
    f(&mut q, &mut t);
    q.w.r.x = 3;
    println!("{}", s.x + t.x);
}
