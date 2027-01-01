// Enums of the program and of core: the tag and the payloads are fields of a record.
enum Shape {
    Square(u32),
    Rect(u32, u32),
    Empty,
}

fn area(s: &Shape) -> u32 {
    match s {
        Shape::Square(a) => a * a,
        Shape::Rect(a, b) => a * b,
        Shape::Empty => 0,
    }
}

fn half(x: u32) -> Option<u32> {
    if x % 2 == 0 {
        Some(x / 2)
    } else {
        None
    }
}

fn run(x: u32) -> u32 {
    let mut n = area(&Shape::Rect(x, 2));
    if let Some(h) = half(x) {
        n += h;
    }
    n
}

fn main() {
    println!("{}", run(4));
    println!("{}", run(5));
}
