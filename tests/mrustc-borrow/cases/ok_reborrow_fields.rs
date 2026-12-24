// rustc: ok
// nfcxx: ok
struct S { x: i32, y: i32 }
fn f(s: &mut S) -> i32 {
    let a = &mut s.x;
    let b = &mut s.y;
    *a = 1;
    *b = 2;
    let c = &mut s.x;
    *c += 1;
    s.x + s.y
}
fn main() {
    let mut s = S { x: 0, y: 0 };
    println!("{}", f(&mut s));
}
