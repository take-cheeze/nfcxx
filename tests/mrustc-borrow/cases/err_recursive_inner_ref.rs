// rustc: E0506
// nfcxx: error
// A write to what an inner node borrows.
#![allow(warnings)]
struct Node<'a> { v: &'a i32, next: Option<Box<Node<'a>>> }
fn main() { let x = 1; let mut y = 2; let mut h = Node { v: &x, next: Some(Box::new(Node { v: &y, next: None })) }; h.v = &x; y = 5; println!("{}", h.next.unwrap().v); }
