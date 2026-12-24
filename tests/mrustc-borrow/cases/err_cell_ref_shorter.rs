// rustc: E0597
// nfcxx: error
// A Cell<&T> made to point to a local that ends first.
use std::cell::Cell;
fn main() {
    let x = 1;
    let c = Cell::new(&x);
    {
        let y = 2;
        c.set(&y);
    }
    println!("{}", c.get());
}
