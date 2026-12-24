// rustc: ok
// nfcxx: ok
// A function that returns an Option<&mut i32> into a struct.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct O<'a> {
    r: Option<&'a mut S>,
    n: i32,
}
fn g<'b>(o: &'b mut O) -> Option<&'b mut i32> {
    match &mut o.r {
        Some(p) => Some(&mut p.x),
        None => None,
    }
}

fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut o = O {
        r: Some(&mut s),
        n: 0,
    };
    if let Some(k) = g(&mut o) {
        *k = 3;
    }
    o.n = 1;
    println!("{}", o.n);
}
