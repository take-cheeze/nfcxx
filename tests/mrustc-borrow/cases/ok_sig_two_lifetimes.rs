// Two lifetimes: the result borrows from the first argument only, so the second is free again
// after the call. With a bound `'b: 'a` the result may borrow from either.
// rustc: ok
// nfcxx: ok
fn first<'a, 'b>(a: &'a i32, _b: &'b i32) -> &'a i32 {
    a
}
fn either<'a, 'b: 'a>(a: &'a i32, b: &'b i32) -> &'a i32 {
    if *a > 0 { a } else { b }
}
fn main() {
    let x = 1;
    let mut y = 2;
    let r = first(&x, &y);
    y = 3;
    let z = 4;
    let s = either(&x, &z);
    println!("{}", *r + y + *s);
}
