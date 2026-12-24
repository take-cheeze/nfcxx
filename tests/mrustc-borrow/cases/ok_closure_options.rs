// rustc: ok
// nfcxx: ok
// The closure methods of Option and Result.
#![allow(warnings)]
fn t14() { let x: Result<i32, String> = Ok(1); let y = x.map(|a| a + 1).unwrap_or_else(|e| e.len() as i32); println!("{}", y); let o = Some(2).and_then(|a| if a > 1 { Some(a) } else { None }); println!("{:?}", o); }
fn main() { t14(); }
