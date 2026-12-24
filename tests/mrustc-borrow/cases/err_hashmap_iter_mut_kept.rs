// rustc: E0499
// nfcxx: error
// References from iter_mut are kept over an insert.
use std::collections::HashMap;
fn main() {
    let mut m: HashMap<i32, i32> = HashMap::new();
    m.insert(1, 1);
    let mut a = Vec::new();
    for (_, v) in m.iter_mut() {
        a.push(v);
    }
    m.insert(2, 2);
    *a[0] = 3;
}
