// rustc: ok
// nfcxx: refused
// Both children borrowed at once: a recursive value is one place.
#![allow(warnings)]
struct T { v: i32, l: Option<Box<T>>, r: Option<Box<T>> }
fn main() { let mut t = T { v: 1, l: None, r: None }; { let a = &mut t.l; let b = &mut t.r; *a = None; *b = Some(Box::new(T { v: 2, l: None, r: None })); } println!("{}", t.r.is_some()); }
