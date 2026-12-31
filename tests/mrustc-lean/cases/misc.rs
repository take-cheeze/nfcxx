// Division (which can fail), casts, tuples, nested structs, a nested loop, an early return, signed numbers.
struct Acc {
    total: u64,
    count: u32,
}

struct Stats {
    acc: Acc,
    max: i32,
    seen: bool,
}

fn gcd(a: u64, b: u64) -> u64 {
    let mut a = a;
    let mut b = b;
    while b != 0 {
        let t = a % b;
        a = b;
        b = t;
    }
    a
}

fn div_rem(a: i32, b: i32) -> (i32, i32) {
    (a / b, a % b)
}

fn add(acc: &mut Acc, v: u32) {
    acc.total = acc.total.wrapping_add(v as u64);
    acc.count = acc.count.wrapping_add(1);
}

fn note(s: &mut Stats, v: i32) -> bool {
    if v < 0 {
        return false;
    }
    add(&mut s.acc, v as u32);
    if !s.seen || v > s.max {
        s.max = v;
    }
    s.seen = true;
    true
}

fn mean(s: &Stats) -> u64 {
    s.acc.total / (s.acc.count as u64)
}

fn triangle(n: u32) -> u32 {
    let mut total: u32 = 0;
    let mut i: u32 = 0;
    while i < n {
        let mut j: u32 = 0;
        while j <= i {
            total = total.wrapping_add(j ^ i);
            j = j.wrapping_add(1);
        }
        i = i.wrapping_add(1);
    }
    total
}

fn run(a: i32, b: i32, c: i32) -> (u64, i32, u32) {
    let mut s = Stats { acc: Acc { total: 0, count: 0 }, max: 0, seen: false };
    let mut ok: u32 = 0;
    if note(&mut s, a) { ok = ok.wrapping_add(1); }
    if note(&mut s, b) { ok = ok.wrapping_add(1); }
    if note(&mut s, c) { ok = ok.wrapping_add(1); }
    (mean(&s), s.max, ok)
}

fn clamp(x: u32, y: u32) -> u32 {
    x.saturating_add(y).saturating_sub(1)
}

fn main() {
    println!("{}", gcd(1071, 462));
    let (q, r) = div_rem(-17, 5);
    println!("{} {}", q, r);
    println!("{}", triangle(9));
    let (m, x, k) = run(7, -3, 12);
    println!("{} {} {}", m, x, k);
    println!("{} {}", clamp(u32::MAX, 5), clamp(0, 0));
}
