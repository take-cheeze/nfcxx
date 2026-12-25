// rustc: ok
// nfcxx: ok
// Closures over the iterators of maps, sets and a VecDeque, and functions that return what they collected.
#![allow(warnings)]
use std::collections::*;
fn a(m: &HashMap<i32,String>) -> usize { m.values().map(|v| v.len()).sum() }
fn b(m: &BTreeMap<i32,String>) -> Vec<&String> { m.iter().filter(|(k,_)| **k > 1).map(|(_,v)| v).collect() }
fn c(m: &mut HashMap<i32,String>) { m.values_mut().for_each(|v| v.push('x')); m.iter_mut().for_each(|(k,v)| v.push('y')); }
fn d(s: &HashSet<i32>) -> i32 { s.iter().copied().max().unwrap_or(0) }
fn e(q: &VecDeque<String>) -> bool { q.iter().any(|x| x.len() > 1) }
fn f(m: &BTreeMap<String,i32>) -> Vec<&String> { m.keys().collect() }
fn main(){ let mut m=HashMap::new(); m.insert(1,String::from("a")); let mut t=BTreeMap::new(); t.insert(2,String::from("b")); c(&mut m); let mut s=HashSet::new(); s.insert(1); let mut q=VecDeque::new(); q.push_back(String::from("zz")); let mut k=BTreeMap::new(); k.insert(String::from("k"),1); let mut i=VecDeque::new(); i.push_back(1); 
 println!("{} {} {} {} {} {}", a(&m), b(&t).len(), d(&s), e(&q), f(&k).len(), i.len()); }
