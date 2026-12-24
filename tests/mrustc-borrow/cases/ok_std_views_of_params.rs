// rustc: ok
// nfcxx: ok
// Functions that return an element, two halves or an iterator item of an argument, and references in containers.
#![allow(warnings)]
use std::fmt;
use std::rc::Rc;
use std::cell::Cell;
struct S<'a> { r: &'a i32, n: i32 }
enum K<'a> { R(&'a i32), V(Vec<i32>), N }
struct W<'a>(&'a str);
impl<'a> fmt::Debug for W<'a> { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { f.debug_struct("W").field("a", &self.0).finish() } }
fn first<'a>(v: &'a Vec<i32>) -> Option<&'a i32> { let a = v.first()?; Some(a) }
fn res<'a>(v: &'a [i32], n: usize) -> Result<&'a i32, String> { if n < v.len() { Ok(&v[n]) } else { Err(String::from("no")) } }
fn two<'a>(v: &'a [i32]) -> Result<&'a i32, String> { let a = res(v, 0)?; let b = res(v, 1)?; if *a > *b { Ok(a) } else { Ok(b) } }
fn stash<'a, 'b>(v: &mut Vec<&'a i32>, x: &'a i32) { v[0] = x; }
fn each(v: &mut [i32]) { for x in v.iter_mut() { *x += 1; } }
fn halves(v: &mut [i32]) -> (&mut [i32], &mut [i32]) { v.split_at_mut(1) }
fn t0() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abc");
    let a = first(&v); println!("{:?}", a); v.push(1);
}
fn t1() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abc");
    let a = two(&v); if let Ok(p) = a { println!("{}", p); } v[0] = 5;
}
fn t2() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abc");
    let n = s.chars().count(); s.push('d'); println!("{}", n);
}
fn t3() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abc");
    let w = vec![&x, &y]; let mut it = w.into_iter(); println!("{:?}", it.next()); x = 4;
}
fn t4() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abc");
    let mut w = vec![&x]; stash(&mut w, &y); println!("{}", w[0]); y = 5;
}
fn t5() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abc");
    let (a, b) = halves(&mut v); a[0] = 1; b[0] = 2; v[0] = 3;
}
fn t6() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abc");
    let k = vec![K::R(&x), K::V(vec![1]), K::N]; if let K::R(r) = &k[0] { println!("{}", r); } x = 2;
}
fn t7() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abc");
    let w = W(&s); println!("{:?}", w); s.push('x');
}
fn t8() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abc");
    { let mut w = vec![&mut x, &mut y]; for p in w.iter_mut() { **p += 1; } } x = 3;
}
fn t9() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abc");
    let mut it = v.iter_mut(); let a = it.next(); let b = it.next(); if let Some(p) = a { *p = 1; } if let Some(p) = b { *p = 1; } v[1] = 3;
}
fn t10() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abc");
    let mut w = vec![S { r: &x, n: 1 }]; w.push(S { r: &y, n: 2 }); println!("{}", w[1].r); y = 9;
}
fn t11() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abc");
    let a = vec![&x]; let b = a.clone(); drop(a); println!("{}", b[0]); x = 3;
}
fn t12() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abc");
    let b = Box::new(K::R(&x)); match &*b { K::R(r) => println!("{}", r), _ => {} } x = 2;
}
fn t13() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abc");
    v.sort(); v.reverse(); v.swap(0, 1); v.dedup(); println!("{:?}", v);
}
fn t14() {
    let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abc");
    let t = format!("{}-{}", x, s); s = t; println!("{:?} {:?}", s, v);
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
}
