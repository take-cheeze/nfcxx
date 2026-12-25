// rustc: ok
// nfcxx: ok
// A list of boxed nodes.
#![allow(warnings)]
struct Node { v: i32, next: Option<Box<Node>> }
fn main() { let mut h: Option<Box<Node>> = None; for i in 0..3 { h = Some(Box::new(Node { v: i, next: h })); } let mut s = 0; let mut c = &h; while let Some(n) = c { s += n.v; c = &n.next; } println!("{}", s); }
