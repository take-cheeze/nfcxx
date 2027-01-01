// lean: ok
// left-out: pick
// left-out: caller
// kept: plain
// A function outside the subset (it returns a reference) is left out with its callers; the others are written.
fn pick<'a>(a: &'a mut u32, b: &'a mut u32, first: bool) -> &'a mut u32 {
    if first { a } else { b }
}

fn caller(x: &mut u32, y: &mut u32) -> u32 {
    *pick(x, y, true) = 9;
    *x
}

fn plain(x: u32) -> u32 {
    x.wrapping_mul(3)
}

fn main() {
    let mut a = 1u32;
    let mut b = 2u32;
    println!("{} {}", caller(&mut a, &mut b), plain(b));
}
