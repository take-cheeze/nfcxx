use std::hint::black_box;

fn main() {
    for x in [2.5, 3.5, -2.5, -3.5] {
        let d = black_box(x as f64);
        let f = black_box(x as f32);
        println!("{} {} {} {}", d.round_ties_even(), f.round_ties_even(), d.round(), f.round());
    }
    let n = black_box(-3);
    println!("{} {}", black_box(2.0f32).powi(n), black_box(2.0f64).powi(n));
}
