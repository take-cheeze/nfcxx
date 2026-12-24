// rustc: E0506
// nfcxx: error
// diag: loan-conflict
// The referent of an Option<&mut S> field is written while the struct is used.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct O<'a> {
    r: Option<&'a mut S>,
    n: i32,
}
fn f(o: &mut O) -> i32 {
    if let Some(p) = &mut o.r {
        o.r = None;
        p.x = 1;
    }
    o.n
}
fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut o = O {
        r: Some(&mut s),
        n: 0,
    };
    println!("{}", f(&mut o));
    println!("{}", s.x);
}
