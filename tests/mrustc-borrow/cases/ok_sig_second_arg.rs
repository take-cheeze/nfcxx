// rustc: ok
// nfcxx: ok
// The result borrows from the second argument only, by the signature: self is free after the call.
struct S { x: i32, y: i32 }
impl S { fn p<'a>(&self, o: &'a i32) -> &'a i32 { o } }
fn main() {
let mut s = S{x:1,y:2}; let k = 3; let r = s.p(&k); s.x = 5; println!("{}", *r + s.x + s.y);
}
