// rustc: ok
// nfcxx: ok
// Cell::replace gives back the reference that the cell held.
use std::cell::Cell;
fn main() {
    let x = 1;
    let y = 2;
    let c = Cell::new(&x);
    let o = c.replace(&y);
    println!("{} {}", o, c.get());
}
