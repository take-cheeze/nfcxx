// rustc: E0597
// nfcxx: error
// The same for a guard in a struct, and a cell that needs no drop.
use std::cell::{Ref, RefCell};
struct G<'a> {
    g: Ref<'a, i32>,
    n: i32,
}
fn main() {
    let o;
    let c = RefCell::new(1);
    o = G {
        g: c.borrow(),
        n: 1,
    };
}
