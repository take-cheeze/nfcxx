// rustc: ok
// nfcxx: ok
// A function that sets an Option<&mut S> field.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct O<'a> {
    r: Option<&'a mut S>,
    n: i32,
}
fn st<'a>(o: &mut O<'a>, t: &'a mut S) {
    o.r = Some(t);
}

fn main() {
    let mut t = S { x: 1, y: 2 };
    let mut o = O { r: None, n: 0 };
    st(&mut o, &mut t);
    if let Some(p) = o.r {
        p.x = 5;
    }
    println!("{}", t.x);
}
