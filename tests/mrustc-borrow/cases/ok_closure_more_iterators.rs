// rustc: ok
// nfcxx: ok
// Other adaptors, sums, extend, and closures that call closures.
#![allow(warnings)]
fn t20() { let v = vec![1, 2, 3, 4]; let w: Vec<&i32> = v.iter().take_while(|x| **x < 3).collect(); let z: Vec<i32> = v.iter().filter_map(|x| if *x > 2 { Some(x * 2) } else { None }).collect(); println!("{} {}", w.len(), z.len()); }
fn t21() { let v = vec![1, 2]; let w = v.iter().find(|x| **x == 2); if let Some(x) = w { println!("{}", x); } let mut it = v.iter().map(|x| x * 2); while let Some(y) = it.next() { println!("{}", y); } }
fn t23() { let mut w: Vec<i32> = Vec::new(); let v = vec![1]; w.extend(v.iter().map(|x| x + 1)); w.extend(v.iter()); println!("{}", w.len()); }
fn t24() { let s: i32 = vec![1, 2].into_iter().filter(|x| *x > 1).sum(); println!("{}", s); let p: i32 = (1..4).product(); println!("{}", p); }
fn t33() { let v = vec![1, 2]; let mut total = 0; let mut n = 0; for x in v.iter().inspect(|_| n += 1) { total += x; } println!("{} {}", total, n); }
fn t34() { let names = vec!["a", "b"]; let up: Vec<String> = names.iter().map(|n| n.to_uppercase()).collect(); println!("{}", up.join("-")); let l = names.iter().map(|n| n.len()).max().unwrap_or(0); println!("{}", l); }
mod m35 {
    fn apply<F: Fn(i32) -> i32>(f: F, x: i32) -> i32 { f(x) }
    pub fn t35() { let k = 2; println!("{}", apply(|a| a + k, 1)); let v = vec![1]; println!("{}", v.iter().map(|x| apply(|a| a * k, *x)).sum::<i32>()); }
}
fn main() { t20(); t21(); t23(); t24(); t33(); t34(); m35::t35(); }
