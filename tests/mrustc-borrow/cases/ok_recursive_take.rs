// rustc: ok
// nfcxx: ok
// take() on the link of a node, and its fields moved out of the box.
#![allow(warnings)]
struct Node { v: i32, next: Option<Box<Node>> }
fn pop(h: &mut Option<Box<Node>>) -> Option<i32> { match h.take() { None => None, Some(n) => { *h = n.next; Some(n.v) } } }
fn main() { let mut h = Some(Box::new(Node { v: 1, next: None })); println!("{}", pop(&mut h).unwrap()); println!("{}", h.is_none()); }
