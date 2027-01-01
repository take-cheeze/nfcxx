// What the checker's IR only approximates is left out: a Box and a Vec (modelled by one element), a slice (without its
// indexes) and library calls. `plain` is the program's own and exact.
struct P {
    x: u32,
}

fn boxed(k: u32) -> u32 {
    let mut b = Box::new(P { x: k });
    b.x += 1;
    b.x
}

fn vecs(k: u32) -> u32 {
    let mut v = vec![1u32, 2, 3];
    v[1] = k;
    v[0] + v[1]
}

fn sliced(k: usize) -> u32 {
    let a = [1u32, 2, 3];
    let s: &[u32] = &a;
    s[k]
}

fn swapped(x: u32) -> u32 {
    let mut a = x;
    let mut b = 5;
    std::mem::swap(&mut a, &mut b);
    a * 10 + b
}

fn plain(x: u32) -> u32 {
    x * 3
}

fn main() {
    println!("{} {} {} {} {}", boxed(1), vecs(5), sliced(2), swapped(2), plain(2));
}
