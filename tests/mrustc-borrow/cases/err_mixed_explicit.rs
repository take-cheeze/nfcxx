// rustc: E0502
// nfcxx: error
// diag: loan-conflict: var0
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
    c.set(c.get());
    C::set(&mut c, c.get());
    let _n = c.n;
}
