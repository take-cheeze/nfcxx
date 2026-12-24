// rustc: ok
// nfcxx: ok
// Closures given to the methods of an iterator, and what they yield collected.
#![allow(warnings)]
fn t01() { let v = vec![1, 2, 3]; let k = 5; let s: Vec<i32> = v.iter().map(|x| x + k).collect(); println!("{}", s.len()); }
fn t02() { let mut v = vec![1, 2]; let n = { let w: Vec<&i32> = v.iter().filter(|x| **x > 1).collect(); w.len() }; v.push(3); println!("{}", n); }
fn t03() { let mut out: Vec<&i32> = Vec::new(); let v = vec![1, 2]; v.iter().for_each(|x| out.push(x)); println!("{}", out.len()); }
fn t05() { let v = vec![1, 2]; println!("{} {}", v.iter().any(|x| *x == 1), v.iter().all(|x| *x > 0)); println!("{:?}", v.iter().position(|x| *x == 2)); }
fn t06() { let v = vec![1, 2]; let s = v.iter().fold(0, |a, b| a + b); println!("{} {}", s, v.iter().count()); println!("{:?} {:?}", v.iter().max(), v.iter().min()); }
fn t07() { let v = vec![String::from("a")]; let w: Vec<(usize, &String)> = v.iter().enumerate().collect(); println!("{}", w.len()); let z: Vec<(&String, usize)> = v.iter().zip(vec![1usize]).collect(); println!("{}", z.len()); }
fn t08() { let a = vec![1, 2]; let b = vec![3]; let w: Vec<i32> = a.iter().chain(b.iter()).rev().skip(1).take(2).cloned().collect(); println!("{}", w.len()); let z: Vec<i32> = a.iter().copied().collect(); println!("{}", z.len()); }
fn t11() { let mut n = 0; let v = vec![1, 2]; v.iter().for_each(|x| n += x); n += 1; println!("{}", n); }
fn t12() { let mut v = vec![String::new()]; v.iter_mut().for_each(|s| s.push('a')); println!("{}", v[0]); let w: Vec<String> = v.into_iter().map(|s| s + "x").collect(); println!("{}", w[0]); }
fn t15() { let t: Vec<usize> = (0..3).map(|i| i * 2).collect(); println!("{}", t.len()); for i in (0..3).filter(|i| i % 2 == 0) { println!("{}", i); } }
fn t16() { let v = vec![String::from("a")]; let t: Vec<usize> = v.iter().map(String::len).collect(); println!("{}", t.len()); let m = v.iter().map(|s| s.len()).max(); println!("{:?}", m); }
fn t17() { let v = vec![1.5, 2.5]; let m = v.iter().cloned().fold(f64::MIN, f64::max); println!("{}", m); }
fn main() { t01(); t02(); t03(); t05(); t06(); t07(); t08(); t11(); t12(); t15(); t16(); t17(); }
