// rustc: ok
// nfcxx: ok
// get_mut, make_mut and try_unwrap.
use std::rc::Rc;
fn main() {
    let mut a = Rc::new(5);
    *Rc::get_mut(&mut a).unwrap() += 1;
    *Rc::make_mut(&mut a) += 1;
    println!("{}", a);
    if let Ok(n) = Rc::try_unwrap(a) {
        println!("{}", n);
    }
}
