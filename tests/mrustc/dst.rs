use std::fmt::Debug;
use std::mem::{align_of_val, size_of_val};
use std::rc::Rc;
use std::sync::Arc;

// size_of_val/align_of_val of a struct with an unsized tail (a slice or a dyn), Rc<str> and Arc<[u8]>.
struct Tail<T: ?Sized> {
    a: u8,
    t: T,
}

// A zero-sized value boxed: Box::new stores nothing through the dangling pointer.
struct Zst;
trait Name {
    fn name(&self) -> &'static str;
}
impl Name for Zst {
    fn name(&self) -> &'static str {
        "zst"
    }
}

fn main() {
    let a: Arc<[u8]> = Arc::from(&b"hello"[..]);
    let r: Rc<str> = Rc::from("abc");
    let d: Arc<dyn Debug> = Arc::new(7u64);
    let t: Box<Tail<[u16]>> = Box::new(Tail { a: 1, t: [1u16, 2, 3] });
    let td: &Tail<dyn Debug> = &Tail { a: 2, t: 5u32 };
    let dd: &dyn Debug = &(1u8, 2u64);
    println!("{:?} {:?} {:?} {}", a, r, d, t.a + td.a);
    println!("{} {} {} {}", size_of_val(&*t), align_of_val(&*t), size_of_val(td), align_of_val(td));
    println!("{} {} {}", size_of_val(dd), align_of_val(dd), size_of_val(&*a));
    let z: Box<dyn Name> = Box::new(Zst);
    println!("{} {}", z.name(), size_of_val(&*z));
}
