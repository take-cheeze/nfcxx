// rustc: ok
// nfcxx: refused
// An iterator that moves its own reference along the list: such a function gets no summary yet.
#![allow(warnings)]
struct Node { v: i32, next: Option<Box<Node>> }
fn mk(v: i32, next: Option<Box<Node>>) -> Option<Box<Node>> { Some(Box::new(Node { v, next })) }
struct It<'a> { c: Option<&'a Node> }
impl<'a> Iterator for It<'a> { type Item = &'a i32; fn next(&mut self) -> Option<&'a i32> { match self.c { Some(n) => { self.c = n.next.as_deref(); Some(&n.v) } None => None } } }
fn main() { let h = mk(1, mk(2, None)); let mut s = 0; for v in (It { c: h.as_deref() }) { s += *v; } println!("{}", s); }
