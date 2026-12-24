// rustc: E0506
// nfcxx: error
// mem::replace on the link leaves the reference of the outer node.
#![allow(warnings)]
struct Node<'a> { v: &'a i32, next: Option<Box<Node<'a>>> }
fn main() { let mut y = 1; let x = 2; let mut h = Node { v: &y, next: Some(Box::new(Node { v: &x, next: None })) }; let t = std::mem::replace(&mut h.next, None); y = 2; println!("{} {}", h.v, t.is_some()); }
