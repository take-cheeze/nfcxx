// rustc: ok
// nfcxx: ok
// Only the method call gets a two-phase receiver.
struct C {
    n: i32,
}
impl C {
    fn get(&self) -> i32 {
        self.n
    }
    fn set(&mut self, v: i32) {
        self.n = v;
    }
}
fn main() {
    let mut c = C { n: 1 };
    C::set(&mut c, 2);
    c.set(c.get());
    let _n = c.n;
}
