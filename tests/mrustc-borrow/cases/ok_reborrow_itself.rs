// rustc: ok
// nfcxx: ok
// A reference assigned a reborrow of itself, in a loop.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
fn f(s: &mut S, k: bool) -> i32 {
    let mut r = &mut *s;
    for i in 0..3 {
        r = &mut *r;
        r.x += i;
    }
    let b = &mut r.x;
    *b = 1;
    r.y
}
fn main() {
    let mut s = S { x: 1, y: 2 };
    println!("{}", f(&mut s, true));
}
