// rustc: E0505
// nfcxx: error
// A list dropped while a node is borrowed.
#![allow(warnings)]
struct Node { v: i32, next: Option<Box<Node>> }
fn mk(v: i32, next: Option<Box<Node>>) -> Option<Box<Node>> { Some(Box::new(Node { v, next })) }
fn main() { let h = mk(1, None); let r = h.as_ref(); drop(h); println!("{}", r.is_some()); }
