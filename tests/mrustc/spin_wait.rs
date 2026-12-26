// A loop that waits for another thread reads the flag each time, also when it was read before.
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
fn main() {
    let f = Arc::new(AtomicBool::new(false));
    let g = f.clone();
    let t = std::thread::spawn(move || { std::thread::sleep(std::time::Duration::from_millis(20)); g.store(true, Ordering::Release); });
    let mut n = 0u64;
    if !f.load(Ordering::Acquire) { while !f.load(Ordering::Acquire) { n = n.wrapping_add(1); } }
    t.join().unwrap();
    println!("woke {}", f.load(Ordering::Relaxed) && n > 0);
}
