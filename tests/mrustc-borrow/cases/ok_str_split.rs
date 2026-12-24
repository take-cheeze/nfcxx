// rustc: ok
// nfcxx: ok
// The pieces of a str.
#![allow(warnings)]
fn t09() { let s = String::from("b a"); let mut v: Vec<&str> = s.split(' ').collect(); v.sort(); println!("{}", v.len()); let u: String = s.chars().rev().collect(); println!("{}", u); }
fn t10() { let s = String::from("b a"); let v: Vec<String> = s.split_whitespace().map(|x| x.to_string()).collect(); println!("{}", v.join(",")); }
fn t19() { let s = "k=v"; if let Some((k, v)) = s.split_once('=') { println!("{} {}", k, v); } let mut it = s.splitn(2, '='); println!("{:?}", it.next()); }
mod m30 {
    fn words(s: &str) -> Vec<&str> { s.split(' ').filter(|w| !w.is_empty()).collect() }
    pub fn t30() { let s = String::from("a  b"); for (i, w) in words(&s).iter().enumerate() { println!("{} {}", i, w); } let n: usize = s.lines().map(|l| l.len()).sum(); println!("{}", n); }
}
fn t31() { let s = "1 2"; let v: Vec<i32> = s.split(' ').map(|x| x.parse().unwrap()).collect(); println!("{}", v.len()); }
fn t32() { let mut seen: Vec<String> = Vec::new(); let s = String::from("a b"); s.split(' ').for_each(|w| { if !w.is_empty() { seen.push(w.to_string()); } }); println!("{}", seen.len()); }
fn t43() { let v = vec![1, 2, 3]; let s: String = v.iter().map(|x| x.to_string()).collect::<Vec<_>>().join(","); println!("{}", s); }
fn t48() { let s = String::from("k=v;a=b"); for kv in s.split(';') { let mut p = kv.split('='); let k = p.next().unwrap(); let v = p.next().unwrap_or(""); println!("{} {}", k, v); } }
fn t49() { let s = "abc"; let n = s.chars().filter(|c| *c != 'b').count(); let u: String = s.chars().map(|c| c.to_ascii_uppercase()).collect(); println!("{} {}", n, u); let b = s.bytes().map(|b| b as u32).sum::<u32>(); println!("{}", b); }
fn main() { t09(); t10(); t19(); m30::t30(); t31(); t32(); t43(); t48(); t49(); }
