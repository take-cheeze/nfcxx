// rustc: E0499
// nfcxx: error
struct S { x: i32, y: i32 }
fn f(s: &mut S) -> i32 {
    let a = &mut s.x;
    let b = &mut s.x;
    *a = 1;
    *b = 2;
    s.x
}
fn main() {
    let mut s = S { x: 0, y: 0 };
    println!("{}", f(&mut s) + s.y);
}
