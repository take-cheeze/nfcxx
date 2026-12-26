// A function item in a local whose address is taken: the local has the function's address, so it needs 8 bytes (it had 1, and the
// store went over what is next to it in the frame).
#[inline(never)]
fn run(f: &dyn Fn(i64) -> i64, x: i64) -> i64 {
    f(x) + 1
}
#[inline(never)]
fn double(x: i64) -> i64 {
    x * 2
}
#[inline(never)]
fn call(x: i64) -> i64 {
    let f = double;
    run(&f, x)
}
fn main() {
    let (mut a, mut b, mut c, mut d) = (1i64, 2i64, 3i64, 4i64);
    for i in 0..4 {
        a += call(b);
        b ^= call(c + i);
        c += call(d);
        d -= call(a);
    }
    println!("{a} {b} {c} {d}");
}
