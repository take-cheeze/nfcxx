// A shared reborrow through a `&mut S` parameter, then a write to the place it borrows.
// rustc: E0506
// nfcxx: error
// diag: loan-conflict
struct S { x: i32, y: i32 }
fn f(s: &mut S) -> i32 {
    let a = &s.x;
    s.x = 1;
    *a + s.y
}
fn main() {
    let mut s = S { x: 0, y: 0 };
    println!("{}", f(&mut s));
}
