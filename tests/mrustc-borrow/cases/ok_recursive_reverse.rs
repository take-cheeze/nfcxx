// rustc: ok
// nfcxx: ok
// A list reversed by moving its nodes.
#![allow(warnings)]
struct Node { v: i32, next: Option<Box<Node>> }
fn mk(v: i32, next: Option<Box<Node>>) -> Option<Box<Node>> { Some(Box::new(Node { v, next })) }
fn rev(mut h: Option<Box<Node>>) -> Option<Box<Node>> { let mut p = None; while let Some(mut n) = h { h = n.next.take(); n.next = p; p = Some(n); } p }
fn main() { let l = rev(mk(1, mk(2, None))); println!("{}", l.unwrap().v); }
