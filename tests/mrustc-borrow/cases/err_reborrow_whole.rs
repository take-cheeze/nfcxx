// The whole `*s` passed on while a reborrow of a field is live.
// rustc: E0499
// nfcxx: error
// diag: loan-conflict
struct S { x: i32, y: i32 }
fn g(s: &mut S) { s.y += 1; }
fn f(s: &mut S) -> i32 {
    let a = &mut s.x;
    g(s);
    *a = 1;
    s.x
}
fn main() {
    let mut s = S { x: 0, y: 0 };
    println!("{}", f(&mut s));
}
