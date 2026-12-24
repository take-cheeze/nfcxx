// rustc: ok
// nfcxx: ok
// A function that swaps two structs that hold references.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct W<'a> {
    r: &'a mut S,
    n: i32,
}
fn z<'a>(a: &mut W<'a>, b: &mut W<'a>) {
    std::mem::swap(a, b);
}

fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 5, y: 6 };
    let mut w = W { r: &mut s, n: 0 };
    {
        let mut v = W { r: &mut t, n: 1 };
        z(&mut w, &mut v);
    }
    w.r.x = 2;
    println!("{}", w.n);
    println!("{}", t.x + s.x);
}
