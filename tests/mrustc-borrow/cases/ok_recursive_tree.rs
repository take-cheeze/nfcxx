// rustc: ok
// nfcxx: ok
// A tree with two boxed children.
#![allow(warnings)]
struct Tr { v: i32, l: Option<Box<Tr>>, r: Option<Box<Tr>> }
fn ins(t: &mut Tr, v: i32) { let s = if v < t.v { &mut t.l } else { &mut t.r }; match s { Some(n) => ins(n, v), None => *s = Some(Box::new(Tr { v, l: None, r: None })) } }
fn sum(t: &Tr) -> i32 { let mut s = t.v; if let Some(l) = &t.l { s += sum(l); } if let Some(r) = &t.r { s += sum(r); } s }
fn main() { let mut t = Tr { v: 5, l: None, r: None }; ins(&mut t, 3); ins(&mut t, 8); println!("{}", sum(&t)); }
