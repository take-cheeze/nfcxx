// rustc: ok
// nfcxx: ok
// Enums whose variants hold different things in the same bytes, padded values, and `?` on a borrowed str.
#![allow(warnings)]
use std::fmt;
struct G<'a>(&'a i32);
impl<'a> Drop for G<'a> { fn drop(&mut self) { println!("g{}", self.0); } }
struct S<'a> { r: &'a i32, n: i32 }
struct P { a: u8, b: i32 }
enum K<'a> { R(&'a i32), V(Vec<i32>), N }
enum Q<'a> { A(Vec<&'a i32>), B(i32) }
enum H<'a> { G(G<'a>), V(Vec<i32>) }
struct D<'a> { name: &'a str, items: Vec<i32> }
impl<'a> fmt::Display for D<'a> { fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result { write!(f, "{}:", self.name)?; for i in &self.items { write!(f, "{},", i)?; } Ok(()) } }
fn pick<'a>(v: &'a mut Vec<i32>, i: usize) -> Option<&'a mut i32> { v.get_mut(i) }
fn chk<'a>(s: &'a str) -> Result<&'a str, String> { if s.len() > 1 { Ok(&s[1..]) } else { Err(String::from("short")) } }
fn chk2<'a>(s: &'a str) -> Result<&'a str, String> { let t = chk(s)?; chk(t) }
fn sum(v: &[i32]) -> i32 { let mut n = 0; for x in v { n += *x; } n }
fn t0() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abcd");
    let k = K::R(&x); x = 2; println!("{}", x);
}
fn t1() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abcd");
    let mut w = Vec::new(); w.push(K::R(&x)); x = 2; println!("{}", x);
}
fn t2() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abcd");
    let mut q = Q::A(vec![&x]); q = Q::B(1); x = 2; if let Q::B(w) = &q { println!("{}", w); }
}
fn t3() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abcd");
    let d = D { name: &s, items: vec![1] }; println!("{}", d); s.clear();
}
fn t4() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abcd");
    let p = pick(&mut v, 0); if let Some(a) = p { *a = 1; } let q = pick(&mut v, 1); if let Some(a) = q { *a = 1; }
}
fn t5() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abcd");
    let t = chk2(&s); if let Ok(u) = t { println!("{}", u); } s.push('e');
}
fn t6() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abcd");
    let n = sum(&v[1..]); v.push(n); let m = sum(&v); println!("{}", m);
}
fn t7() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abcd");
    let w = vec![P { a: 1, b: 2 }, P { a: 3, b: 4 }]; let mut t = 0; for p in &w { t += p.b + p.a as i32; } println!("{}", t);
}
fn t8() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abcd");
    let o = Some(P { a: 1, b: 2 }); let r: Result<P, String> = Ok(P { a: 1, b: 2 }); if let Some(p) = o { println!("{}", p.b); } if let Ok(p) = r { println!("{}", p.b); }
}
fn t9() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abcd");
    let mut w: Vec<&i32> = Vec::new(); for i in 0..2 { w.push(&x); } println!("{}", w.len()); x = 2;
}
fn t10() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abcd");
    let mut w = vec![S { r: &x, n: 0 }]; let e = &mut w[0]; e.r = &y; println!("{}", w[0].r); y = 3;
}
fn t11() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abcd");
    let mut n = 0; for a in v { n += a; } println!("{}", n);
}
fn t12() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abcd");
    let b = Box::new(S { r: &x, n: 1 }); let c = *b; println!("{}", c.r); x = 2;
}
fn t13() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abcd");
    let p = { let t = &v; &t[0] }; println!("{}", p); v.push(1);
}
fn t14() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abcd");
    let n = { let t = &mut v; t.push(1); t.len() }; println!("{}", n); v.push(1);
}
fn t15() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abcd");
    let n = &{ x + 1 }; let q = &vec![1]; println!("{} {}", n, q.len());
}
fn main() {
    t0();
    t1();
    t2();
    t3();
    t4();
    t5();
    t6();
    t7();
    t8();
    t9();
    t10();
    t11();
    t12();
    t13();
    t14();
    t15();
}
