// rustc: E0597
// nfcxx: refused
// A dead reference stored in a node, read through a part: a part stands for every node, so no more than a refusal.
#![allow(warnings)]
struct Node<'a> { v: &'a i32, next: Option<Box<Node<'a>>> }
fn set<'a>(n: &mut Node<'a>, r: &'a i32) { n.v = r; }
fn main() { let x = 1; let mut h = Node { v: &x, next: None }; { let y = 2; set(&mut h, &y); } println!("{}", h.v); }
