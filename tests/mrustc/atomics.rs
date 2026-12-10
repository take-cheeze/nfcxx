// Atomic read-modify-write operations at several widths (the monomir route lowers them to __atomic_* calls and
// compare-exchange loops), a value returned from several branches (the ordering switch of core's atomic helpers), and
// arrays passed and returned by value.
use std::sync::atomic::{AtomicBool, AtomicI32, AtomicU8, AtomicU64, AtomicUsize, Ordering};
use std::sync::Arc;

fn opaque<T>(v: T) -> T {
    v
}

fn rev(a: [u8; 16]) -> [u8; 16] {
    let mut b = a;
    b.reverse();
    b
}

fn main() {
    let a = AtomicI32::new(5);
    println!("{} {}", a.fetch_max(opaque(9), Ordering::SeqCst), a.fetch_min(opaque(-3), Ordering::Relaxed));
    println!("{:?} {:?}", a.compare_exchange(-3, 7, Ordering::AcqRel, Ordering::Acquire), a.compare_exchange(0, 1, Ordering::SeqCst, Ordering::SeqCst));
    let u = AtomicU8::new(250);
    println!("{} {} {}", u.fetch_add(10, Ordering::SeqCst), u.swap(3, Ordering::SeqCst), u.fetch_max(200, Ordering::SeqCst));
    let b = AtomicBool::new(false);
    println!("{} {}", b.fetch_or(true, Ordering::SeqCst), b.load(Ordering::Acquire));
    let w = AtomicU64::new(u64::MAX - 1);
    println!("{} {}", w.fetch_sub(opaque(2), Ordering::Release), w.fetch_and(0xff, Ordering::SeqCst));
    let n = Arc::new(AtomicUsize::new(0));
    let hs: Vec<_> = (0..4)
        .map(|_| {
            let n = n.clone();
            std::thread::spawn(move || {
                for _ in 0..10000 {
                    n.fetch_add(1, Ordering::Relaxed);
                }
            })
        })
        .collect();
    for h in hs {
        h.join().unwrap();
    }
    println!("{}", n.load(Ordering::SeqCst));
    let mut arr = [0u8; 16];
    for (i, x) in arr.iter_mut().enumerate() {
        *x = i as u8;
    }
    println!("{:?}", &rev(opaque(arr))[..4]);
}
