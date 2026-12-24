// rustc: E0506
// nfcxx: error
// The references of a Vec turned into an iterator.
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
fn main() {
let mut x = 1; let mut y = 2; let mut v = vec![1, 2, 3]; let mut s = String::from("abc");
let w = vec![&x, &y]; let mut it = w.into_iter(); x = 4; println!("{:?}", it.next());
}
