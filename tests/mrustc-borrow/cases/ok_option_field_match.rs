// rustc: ok
// nfcxx: ok
// A match on an Option<&mut S> field.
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
    match &mut o.r {
        Some(p) => {
            p.x = 1;
            p.x
        }
        None => 0,
    }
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
