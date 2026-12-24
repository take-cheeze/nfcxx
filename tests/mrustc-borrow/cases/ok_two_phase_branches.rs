// Two-phase receivers in a function with branches, where another call of the same method passes an
// explicit `&mut`: the dump marks each autoref, so no site has to be matched against the source.
// The implicit reborrow of a `&mut` call argument (`add(v, v.len())`) is two-phase too.
// rustc: ok
// nfcxx: ok
struct C { n: i32 }
impl C {
    fn get(&self) -> i32 { self.n }
    fn set(&mut self, v: i32) { self.n = v; }
}
fn add(v: &mut Vec<i32>, n: usize) { v.push(n as i32); }
fn grow(v: &mut Vec<i32>) { add(v, v.len()); }
fn main() {
    let mut c = C { n: 1 };
    if c.get() > 0 {
        c.set(c.get() + 1);
    } else {
        C::set(&mut c, 3);
    }
    let mut v: Vec<i32> = Vec::new();
    while v.len() < 3 {
        v.push(v.len() as i32);
    }
    grow(&mut v);
    println!("{}", c.get() + v.len() as i32);
}
