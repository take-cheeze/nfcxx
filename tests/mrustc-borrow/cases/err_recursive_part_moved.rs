// rustc: E0382
// nfcxx: error
// A link moved on one path is moved again.
#![allow(warnings)]
struct Node { v: i32, next: Option<Box<Node>> } fn eat(n: Node) {} fn eato(n: Option<Box<Node>>) {}
fn main() { let c = std::env::args().count(); let mut n = Node { v: 1, next: None }; if c > 1 { eato(n.next); } eato(n.next); }
