// A function item has no bytes, and its value is lowered as the function's address: a place for one must hold that, or the
// store writes over what is beside it (`v.sort()` passes `&mut <u32 as PartialOrd>::lt`, and lost the length of `v`).
#[inline(never)]
fn twice(x: u32) -> u32 { x * 2 }
#[inline(never)]
fn key(x: &u32) -> u32 { x % 10 }
#[derive(Clone, Copy)]
struct With<F> { before: u32, f: F, after: u32 }
impl<F: Fn(u32) -> u32> With<F> {
    #[inline(never)]
    fn call(&self) -> u32 { self.before + (self.f)(self.after) }
}
#[inline(never)]
fn through<F: FnMut(u32) -> u32>(mut f: F, n: u32) -> [u32; 3] { let g = &mut f; [g(n), g(n + 1), n] }
#[inline(never)]
fn maybe<F: Fn(u32) -> u32>(f: Option<F>, x: u32) -> u32 { match f { Some(f) => f(x), None => x } }
#[inline(never)]
fn pair<F: Fn(u32) -> u32 + Copy>(f: F, x: u32) -> (u32, F, u32) { (x, f, x + 1) }

fn main() {
    let mut v: Vec<u32> = (0..6).map(|i| 40 - i * 7).collect();
    v.sort();
    println!("{} {:?}", v.len(), v);
    v.push(3);
    v.sort_by_key(key);
    println!("{} {:?}", v.len(), v);
    v.sort_unstable();
    println!("{} {:?}", v.len(), v);
    let mut long: Vec<u32> = (0..50u32).map(|i| i.wrapping_mul(2654435761) >> 20).collect();
    long.sort();
    println!("{} {}", long.len(), long.windows(2).all(|w| w[0] <= w[1]));
    let mut names = vec![String::from("pear"), String::from("fig"), String::from("apple")];
    names.sort();
    names.dedup();
    println!("{} {:?} {:?}", names.len(), names, names.iter().map(String::len).collect::<Vec<_>>());
    println!("{:?} {:?}", v.iter().copied().map(twice).max(), v.iter().min());
    let w = With { before: 1, f: twice, after: 20 };
    let c = w;
    println!("{} {} {} {}", w.call(), c.before, c.after, std::mem::size_of_val(&c));
    println!("{:?} {} {}", through(twice, 4), maybe(Some(twice), 8), maybe(if v.len() > 90 { Some(twice) } else { None }, 9));
    let (a, f, b) = pair(twice, 5);
    let g = [f, f];
    let p: fn(u32) -> u32 = f;
    let k = move |x: u32| f(x) + a;
    println!("{} {} {} {} {}", a, b, g[1](6), p(7), k(8));
}
