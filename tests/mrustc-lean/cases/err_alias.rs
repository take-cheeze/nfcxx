// lean: error
// Two `&mut` of one value at once: the borrow checker rejects it, and nothing is translated (passing each
// reference as a value of its own would be wrong here).
fn swap(a: &mut u32, b: &mut u32) {
    let t = *a;
    *a = *b;
    *b = t;
}

fn main() {
    let mut x = 1u32;
    let a = &mut x;
    let b = &mut x;
    swap(a, b);
    println!("{}", x);
}
