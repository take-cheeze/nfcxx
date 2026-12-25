// rustc: ok
// nfcxx: ok
// sort_by, sort_by_key and retain, with captures.
#![allow(warnings)]
fn t04() { let mut v = vec![3, 1]; v.sort_by(|a, b| b.cmp(a)); let k = 2; v.sort_by_key(|a| *a + k); v.retain(|x| *x > k); v.push(1); println!("{}", v[0]); }
fn t18() { let mut v = vec![(1, 2), (0, 1)]; v.sort_by_key(|p| p.0); v.sort_by(|a, b| a.1.cmp(&b.1)); println!("{}", v[0].0); }
fn t37() { let v = vec![3, 1, 2]; let mut ix: Vec<usize> = (0..v.len()).collect(); ix.sort_by(|a, b| v[*a].cmp(&v[*b])); ix.sort_by_key(|i| v[*i]); println!("{}", ix[0]); }
mod m39 {
    struct S { n: i32, s: String }
    pub fn t39() { let mut v = vec![S { n: 1, s: String::from("a") }]; v.sort_by(|a, b| a.s.cmp(&b.s)); v.retain(|x| x.n > 1); println!("{}", v.len()); }
}
mod m40 {
    struct S { n: i32, s: String }
    pub fn t40() { let mut v = vec![S { n: 1, s: String::from("a") }]; v.sort_by_key(|x| x.n); println!("{}", v[0].s); }
}
fn t50() { let mut v = vec![3, 1]; let mut calls = 0; v.sort_by(|a, b| { calls += 1; a.cmp(b) }); println!("{} {}", calls, v[0]); let o: Option<String> = Some(String::from("a")); let l = o.as_ref().map(|s| s.len()).unwrap_or(0); println!("{} {}", l, o.is_some()); }
fn main() { t04(); t18(); t37(); m39::t39(); m40::t40(); t50(); }
