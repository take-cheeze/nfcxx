// `&mut s.x` and `&s.x` through one `&mut S` parameter, both live.
// rustc: E0502
// nfcxx: error
// diag: loan-conflict
struct S { x: i32, y: i32 }
fn f(s: &mut S) -> i32 {
    let a = &mut s.x;
    let b = &s.x;
    *a = 1;
    *b + s.y
}
fn main() {
    let mut s = S { x: 0, y: 0 };
    println!("{}", f(&mut s));
}
