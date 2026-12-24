// `'b: 'a` lets the result borrow from the second argument, which the caller then writes.
// rustc: E0506
// nfcxx: error
// diag: loan-conflict
fn either<'a, 'b: 'a>(a: &'a i32, _b: &'b i32) -> &'a i32 {
    a
}
fn main() {
    let x = 1;
    let mut y = 2;
    let r = either(&x, &y);
    y = 3;
    println!("{}", *r + y);
}
