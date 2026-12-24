// rustc: ok
// nfcxx: ok
// A function that returns a struct of two references.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct T<'a> {
    a: &'a mut S,
    b: &'a mut S,
}
fn mk<'a>(p: &'a mut S, q: &'a mut S) -> T<'a> {
    T { a: q, b: p }
}

fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut t = S { x: 5, y: 6 };
    let w = mk(&mut s, &mut t);
    w.a.x = 2;
    w.b.x = 3;
    s.x = 3;
    println!("{}", s.x + t.x);
}
