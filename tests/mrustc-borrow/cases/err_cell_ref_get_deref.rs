// rustc: E0506
// nfcxx: error
// A reference read back from a cell reaches what set stored there.
use std::cell::Cell;
struct S {
    f: i32,
}
fn main() {
    let x = S { f: 1 };
    let mut y = S { f: 2 };
    let c = Cell::new(&x);
    c.set(&y);
    let r = c.get();
    let q = &r.f;
    y.f = 3;
    println!("{} {}", q, y.f);
}
