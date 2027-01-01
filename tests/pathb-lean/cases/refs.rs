// `&mut` parameters, a call that passes one on, and a borrow of a struct field.
struct Pair {
    a: u32,
    b: u32,
}

fn bump(x: &mut u32, by: u32) {
    *x = x.wrapping_add(by);
}

fn swap(a: &mut u32, b: &mut u32) {
    let t = *a;
    *a = *b;
    *b = t;
}

fn twice(x: &mut u32) -> u32 {
    bump(x, 1);
    bump(x, 2);
    *x
}

fn mix(p: &mut Pair, k: u32) -> u32 {
    bump(&mut p.a, k);
    swap(&mut p.a, &mut p.b);
    if p.a < p.b { p.b - p.a } else { p.a - p.b }
}

fn main() {
    let mut x = 5u32;
    println!("{}", twice(&mut x));
    let mut p = Pair { a: 3, b: 10 };
    println!("{}", mix(&mut p, 4));
    println!("{} {}", p.a, p.b);
}
