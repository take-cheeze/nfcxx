// Values moved out of a Box: what is left of it is freed, and what was moved is dropped once, by its new owner.
struct D(i32);
impl Drop for D { fn drop(&mut self) { println!("drop {}", self.0); } }
struct P { a: D, b: D, n: i32 }
fn take(b: Box<P>) -> D { let a = b.a; println!("taken"); a }
fn whole(b: Box<D>) -> D { *b }
fn cond(b: Box<D>, c: bool) { if c { let d = *b; println!("moved {}", d.0); } println!("end"); }
fn main() {
    let b = Box::new(D(1)); let d = *b; println!("have {}", d.0);
    let a = take(Box::new(P { a: D(2), b: D(3), n: 4 })); println!("got {}", a.0);
    let w = whole(Box::new(D(5))); println!("whole {}", w.0);
    cond(Box::new(D(6)), true); cond(Box::new(D(7)), false);
    for i in 0..3 { let b = Box::new(D(10 + i)); if i == 1 { let x = *b; println!("x {}", x.0); } }
    let v = *Box::new(vec![1, 2, 3]); println!("{}", v.len());
    let z: Box<()> = Box::new(()); *z;
    let s = *Box::new(String::from("abc")); println!("{}", s);
}
