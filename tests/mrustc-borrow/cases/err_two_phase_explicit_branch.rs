// An explicit `&mut c` first argument is not two-phase, also in a function with branches.
// rustc: E0502
// nfcxx: error
struct C { n: i32 }
impl C {
    fn get(&self) -> i32 { self.n }
    fn set(&mut self, v: i32) { self.n = v; }
}
fn main() {
    let mut c = C { n: 1 };
    if c.get() > 0 {
        c.set(c.get() + 1);
    } else {
        C::set(&mut c, c.get() + 3);
    }
    println!("{}", c.get());
}
