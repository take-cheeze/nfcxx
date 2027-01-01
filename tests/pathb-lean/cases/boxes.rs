// A Box of a sized value is the value.
struct P {
    x: u32,
    y: u32,
}

fn boxed(k: u32) -> u32 {
    let mut b = Box::new(P { x: k, y: 2 });
    b.x += 1;
    b.x + b.y
}

fn num(k: u32) -> u32 {
    let mut b = Box::new(k);
    *b += 1;
    let c = b;
    *c * 2
}

fn take(b: Box<P>) -> u32 {
    b.x * b.y
}

fn give(k: u32) -> u32 {
    take(Box::new(P { x: k, y: 3 }))
}

fn main() {
    println!("{}", boxed(1));
    println!("{}", num(2));
    println!("{}", give(3));
}
