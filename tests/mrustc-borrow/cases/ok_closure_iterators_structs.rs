// rustc: ok
// nfcxx: ok
// Closures over a Vec of structs, in methods and functions that return what they yield.
#![allow(warnings)]
mod m13 {
    fn f<'a>(v: &'a [String], p: &str) -> Vec<&'a String> { v.iter().filter(|s| s.starts_with(p)).collect() }
    pub fn t13() { let v = vec![String::from("ab")]; let r; { let p = String::from("a"); r = f(&v, &p); } println!("{}", r.len()); }
}
mod m22 {
    struct P<'a> { a: &'a str }
    pub fn t22() { let s = String::from("a,b"); let w: Vec<P> = s.split(',').map(|x| P { a: x }).collect(); println!("{}", w[0].a); }
}
mod m25 {
    fn f(v: &[String]) -> Option<&str> { v.iter().find_map(|s| if s.len() > 1 { Some(s.as_str()) } else { None }) }
    pub fn t25() { let v = vec![String::from("ab")]; println!("{:?}", f(&v)); }
}
fn t26() { let mut w: Vec<&i32> = Vec::new(); let v = vec![1]; w.extend(v.iter().filter(|x| **x > 0)); println!("{}", w.len()); }
mod m27 {
    struct S { n: i32, s: String }
    fn names(v: &Vec<S>) -> Vec<&str> { v.iter().filter(|x| x.n > 0).map(|x| x.s.as_str()).collect() }
    pub fn t27() { let v = vec![S { n: 1, s: String::from("a") }]; println!("{}", names(&v).len()); }
}
mod m29 {
    struct S { v: Vec<i32> }
    impl S { fn total(&self) -> i32 { self.v.iter().map(|x| x * 2).sum() } fn bump(&mut self, k: i32) { self.v.iter_mut().for_each(|x| *x += k); } fn big<'a>(&'a self, k: i32) -> Vec<&'a i32> { self.v.iter().filter(|x| **x > k).collect() } }
    pub fn t29() { let mut s = S { v: vec![1, 2] }; s.bump(3); println!("{} {}", s.total(), s.big(1).len()); s.bump(1); }
}
fn t36() { let v = vec![vec![1, 2], vec![3]]; let n: usize = v.iter().map(|r| r.len()).sum(); let f: Vec<i32> = v.iter().map(|r| r.iter().sum()).collect(); println!("{} {}", n, f.len()); }
mod m38 {
    struct S { n: i32, s: String }
    pub fn t38() { let v = vec![S { n: 1, s: String::from("a") }]; let m = v.iter().max_by_key(|x| x.n); if let Some(x) = m { println!("{}", x.s); } }
}
fn main() { m13::t13(); m22::t22(); m25::t25(); t26(); m27::t27(); m29::t29(); t36(); m38::t38(); }
