// rustc: E0597
// nfcxx: error
// The function stores its argument in the cell behind a shared reference.
use std::cell::Cell;
fn put<'a>(c: &Cell<&'a i32>, r: &'a i32) {
    c.set(r);
}
fn main() {
    let x = 1;
    let c = Cell::new(&x);
    {
        let y = 2;
        put(&c, &y);
    }
    println!("{}", c.get());
}
