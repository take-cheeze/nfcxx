// rustc: E0597
// nfcxx: error
// A reference into a node of a list that ends.
#![allow(warnings)]
struct Node { v: i32, next: Option<Box<Node>> }
fn mk(v: i32, next: Option<Box<Node>>) -> Option<Box<Node>> { Some(Box::new(Node { v, next })) }
fn last(h: &Node) -> &i32 { match &h.next { Some(n) => last(n), None => &h.v } }
fn main() { let r; { let h = Node { v: 1, next: mk(2, None) }; r = last(&h); } println!("{}", r); }
