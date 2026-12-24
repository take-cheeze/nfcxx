// rustc: ok
// nfcxx: ok
// The same with a shared reference, which the condition reads through.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct R<'a> {
    r: &'a S,
    n: i32,
}
fn cs<'a>(w: &mut R<'a>, t: &'a S) {
    if t.x > w.r.x {
        w.r = t;
    }
}

fn main() {
    let s = S { x: 1, y: 2 };
    let t = S { x: 3, y: 4 };
    let mut w = R { r: &s, n: 0 };
    cs(&mut w, &t);
    println!("{}", w.r.x + s.x + t.x + w.n);
}
