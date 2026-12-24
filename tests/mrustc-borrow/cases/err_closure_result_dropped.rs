// rustc: E0597
// nfcxx: error
// Items made by a closure whose Drop uses the owner.
#![allow(warnings)]
struct D<'a> { r: &'a i32 }
impl<'a> Drop for D<'a> { fn drop(&mut self) { println!("{}", self.r); } }
fn main() { let w: Vec<D>; { let v = vec![1]; w = v.iter().map(|x| D { r: x }).collect(); } }
