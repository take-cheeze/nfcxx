// rustc: ok
// nfcxx: ok
// A program's enum with one variant that holds a reference.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
enum E<'a> {
    Ref(&'a mut S),
    No,
}
fn g(e: E) -> i32 {
    match e {
        E::Ref(p) => {
            p.x = 3;
            p.y
        }
        E::No => 0,
    }
}

fn main() {
    let mut s = S { x: 1, y: 2 };
    let k = g(E::Ref(&mut s));
    let z = g(E::No);
    println!("{}", k + z + s.x);
}
