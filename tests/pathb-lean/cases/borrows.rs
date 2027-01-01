// Functions that return a reference: a shared one is a copy of the value, a `&mut` one the value and the backward
// function that gives back what it was taken from.
struct Pair {
    a: i32,
    b: i32,
}

fn choose<'a>(c: bool, x: &'a mut i32, y: &'a mut i32) -> &'a mut i32 {
    if c {
        x
    } else {
        y
    }
}

fn second<'a>(p: &'a mut Pair) -> &'a mut i32 {
    &mut p.b
}

fn counted<'a>(p: &'a mut Pair, n: &mut i32) -> &'a mut i32 {
    *n += 1;
    &mut p.a
}

// A borrow of a borrow: what one call gives goes into the next.
fn either<'a>(c: bool, p: &'a mut Pair, z: &'a mut i32) -> &'a mut i32 {
    let s = second(p);
    choose(c, s, z)
}

fn larger<'a>(x: &'a i32, y: &'a i32) -> &'a i32 {
    if *x < *y {
        y
    } else {
        x
    }
}

fn add(r: &mut i32, k: i32) {
    *r += k;
}

fn run(c: bool) -> i32 {
    let mut x = 1;
    let mut y = 10;
    let r = choose(c, &mut x, &mut y);
    *r += 5;
    let mut p = Pair { a: 2, b: 3 };
    add(second(&mut p), x);
    x * 10000 + y * 100 + p.b
}

fn chain(c: bool, d: bool) -> i32 {
    let mut p = Pair { a: 2, b: 3 };
    let mut z = 4;
    {
        let mut w = 7;
        let r = either(c, &mut p, &mut z);
        let s = choose(d, r, &mut w);
        add(s, 20);
    }
    p.a * 10000 + p.b * 100 + z
}

fn twice() -> i32 {
    let mut p = Pair { a: 2, b: 3 };
    let mut n = 0;
    *counted(&mut p, &mut n) += 10;
    *counted(&mut p, &mut n) *= 3;
    p.a * 100 + n
}

fn max3(a: i32, b: i32, c: i32) -> i32 {
    *larger(larger(&a, &b), &c)
}

fn main() {
    println!("{} {}", run(true), run(false));
    println!("{} {}", chain(true, true), chain(false, true));
    println!("{}", twice());
    println!("{}", max3(3, 9, 5));
}
