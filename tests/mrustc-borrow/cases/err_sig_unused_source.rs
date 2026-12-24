// The signature lets the result borrow from both arguments, though the body returns only the
// first: a caller is checked against the signature, so the second stays borrowed too.
// rustc: E0506
// nfcxx: error
// diag: loan-conflict
fn first<'a>(a: &'a i32, _b: &'a i32) -> &'a i32 {
    a
}
fn main() {
    let x = 1;
    let mut y = 2;
    let r = first(&x, &y);
    y = 3;
    println!("{}", *r + y);
}
