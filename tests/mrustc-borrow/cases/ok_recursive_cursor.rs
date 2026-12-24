// rustc: ok
// nfcxx: ok
// A &mut cursor that walks to the end of a list.
#![allow(warnings)]
struct Node { v: i32, next: Option<Box<Node>> }
fn push(h: &mut Option<Box<Node>>, v: i32) { let mut c = h; while let Some(n) = c { c = &mut n.next; } *c = Some(Box::new(Node { v, next: None })); }
fn main() { let mut h = None; push(&mut h, 1); push(&mut h, 2); println!("{}", h.unwrap().v); }
