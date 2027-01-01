// What the checker's IR only approximates is left out: a Vec (modelled by one element), a returned
// slice (without its length) and library calls. `plain` is the program's own and exact.

fn vecs(k: u32) -> u32 {
    let mut v = vec![1u32, 2, 3];
    v[1] = k;
    v[0] + v[1]
}

fn sliced(s: &[u32]) -> &[u32] {
    s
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
    println!("{} {} {} {}", vecs(5), sliced(&[1]).len(), swapped(2), plain(2));
}
