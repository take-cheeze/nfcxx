// lean: ok
// left-out: pick
// left-out: caller
// kept: plain
// A function outside the subset (it returns a reference after a loop) is left out with its callers; the others are written.
fn pick<'a>(a: &'a mut u32, n: u32) -> &'a mut u32 {
    let mut i = 0;
    while i < n {
        *a = a.wrapping_add(1);
        i += 1;
    }
    a
}

fn caller(x: &mut u32) -> u32 {
    *pick(x, 2) = 9;
    *x
}

fn plain(x: u32) -> u32 {
    x.wrapping_mul(3)
}

fn main() {
    let mut a = 1u32;
    let b = 2u32;
    println!("{} {}", caller(&mut a), plain(b));
}
