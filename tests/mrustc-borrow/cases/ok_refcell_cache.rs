// rustc: ok
// nfcxx: ok
// A map in a RefCell as a cache.
use std::cell::RefCell;
use std::collections::HashMap;
struct M {
    c: RefCell<HashMap<i32, i32>>,
}
impl M {
    fn get(&self, k: i32) -> i32 {
        if let Some(v) = self.c.borrow().get(&k) {
            return *v;
        }
        self.c.borrow_mut().insert(k, k * 2);
        k * 2
    }
}
fn main() {
    let m = M {
        c: RefCell::new(HashMap::new()),
    };
    println!("{} {}", m.get(1), m.get(1));
}
