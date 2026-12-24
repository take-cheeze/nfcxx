// rustc: ok
// nfcxx: ok
// The same, but the reference that holds it is not used later.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 5, y: 6 };
    let mut p = &mut s;
    for i in 0..3 {
        let q = &mut t;
        if i > 1 {
            p = q;
            p.x = i;
        }
    }
    println!("{}", t.x);
}
