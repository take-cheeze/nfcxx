// rustc: ok
// nfcxx: ok
// The function also writes through w.r around the assignment.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct W<'a> {
    r: &'a mut S,
    n: i32,
}
fn cu<'a>(w: &mut W<'a>, t: &'a mut S) {
    w.r.x = 1;
    if w.n > 0 {
        w.r = t;
    }
    w.r.y = 4;
}

fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 5, y: 6 };
    let mut w = W { r: &mut s, n: 0 };
    cu(&mut w, &mut t);
    w.r.x = 9;
    println!("{}", w.n);
    println!("{}", s.x + t.x);
}
