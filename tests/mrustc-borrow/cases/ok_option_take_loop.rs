// rustc: ok
// nfcxx: ok
// Option::take and setting the field again, in a loop.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct O<'a> {
    r: Option<&'a mut S>,
    n: i32,
}

fn main() {
    let mut a = [1, 2, 3];
    let mut s = S { x: 1, y: 2 };
    let mut o = O {
        r: Some(&mut s),
        n: 0,
    };
    for i in 0..3 {
        if let Some(p) = o.r.take() {
            p.x += i;
            o.r = Some(p);
        }
    }
    println!("{}", o.n);
    println!("{}", s.x);
}
