// rustc: ok
// nfcxx: ok
// A shared struct in a RefCell, changed through two clones.
use std::cell::RefCell;
use std::rc::Rc;
struct Acc {
    n: String,
    v: Vec<i32>,
    t: i32,
}
fn add(a: &Rc<RefCell<Acc>>, k: i32) {
    let mut g = a.borrow_mut();
    g.v.push(k);
    g.t += k;
    g.n.push('x');
}
fn main() {
    let a = Rc::new(RefCell::new(Acc {
        n: String::new(),
        v: Vec::new(),
        t: 0,
    }));
    let b = Rc::clone(&a);
    add(&a, 1);
    add(&b, 2);
    println!("{} {} {}", a.borrow().t, b.borrow().v.len(), a.borrow().n);
}
