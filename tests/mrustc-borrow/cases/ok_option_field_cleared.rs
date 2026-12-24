// rustc: ok
// nfcxx: ok
// Methods that clear the field, always or on some paths, then a match on it.
#![allow(warnings)]
struct S {
    x: i32,
    y: i32,
}
struct O<'a> {
    r: Option<&'a mut S>,
    n: i32,
}
impl<'a> O<'a> {
    fn clr(&mut self) {
        self.r = None;
    }
    fn may(&mut self, k: bool) {
        if k {
            self.r = None;
        }
    }
    fn add(&mut self) {
        if let Some(p) = &mut self.r {
            p.x += 1;
        }
        self.n += 1;
    }
}
fn main() {
    let mut s = S { x: 1, y: 2 };
    let mut o = O {
        r: Some(&mut s),
        n: 0,
    };
    o.may(false);
    o.add();
    o.clr();
    o.add();
    if let Some(p) = &mut o.r {
        p.x = 1;
    }
    println!("{}", o.n);
    println!("{}", s.x);
}
