// rustc: ok
// nfcxx: ok
// Insertion through a &mut to one child or the other.
#![allow(warnings)]
struct T { v: i32, l: Option<Box<T>>, r: Option<Box<T>> }
impl T { fn ins(&mut self, v: i32) { let s = if v < self.v { &mut self.l } else { &mut self.r }; match s { Some(n) => n.ins(v), None => *s = Some(Box::new(T { v, l: None, r: None })) } } }
fn main() { let mut t = T { v: 3, l: None, r: None }; t.ins(1); t.ins(4); println!("{}", t.l.is_some()); }
