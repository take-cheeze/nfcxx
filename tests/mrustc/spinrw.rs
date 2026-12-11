// A spin-style RwLock: upgradeable guard, upgrade through mem::forget, guard drops.
use std::cell::UnsafeCell;
use std::marker::PhantomData;
use std::mem;
use std::sync::atomic::{AtomicUsize, Ordering};

const WRITER: usize = 1;
const UPGRADED: usize = 2;

struct Spin;
struct RwLock<T, R = Spin> {
    phantom: PhantomData<R>,
    lock: AtomicUsize,
    data: UnsafeCell<T>,
}
struct Up<'a, T, R> {
    phantom: PhantomData<R>,
    inner: &'a RwLock<T, R>,
    data: *const T,
}
struct Wr<'a, T, R> {
    phantom: PhantomData<R>,
    inner: &'a RwLock<T, R>,
    data: *mut T,
}

impl<T, R> RwLock<T, R> {
    fn new(v: T) -> Self {
        RwLock { phantom: PhantomData, lock: AtomicUsize::new(0), data: UnsafeCell::new(v) }
    }
    fn try_up(&self) -> Option<Up<T, R>> {
        if self.lock.fetch_or(UPGRADED, Ordering::Acquire) & (WRITER | UPGRADED) == 0 {
            Some(Up { phantom: PhantomData, inner: self, data: unsafe { &*self.data.get() } })
        } else {
            None
        }
    }
    fn up(&self) -> Up<T, R> {
        let mut n = 0;
        loop {
            if let Some(g) = self.try_up() {
                return g;
            }
            n += 1;
            if n > 1000 {
                panic!("stuck {}", self.lock.load(Ordering::Relaxed));
            }
        }
    }
}
impl<'a, T, R> Up<'a, T, R> {
    fn try_upgrade(self) -> Result<Wr<'a, T, R>, Self> {
        if self.inner.lock.compare_exchange_weak(UPGRADED, WRITER, Ordering::Acquire, Ordering::Relaxed).is_ok() {
            let inner = self.inner;
            mem::forget(self);
            Ok(Wr { phantom: PhantomData, inner, data: unsafe { &mut *inner.data.get() } })
        } else {
            Err(self)
        }
    }
    fn upgrade(mut self) -> Wr<'a, T, R> {
        loop {
            self = match self.try_upgrade() {
                Ok(g) => return g,
                Err(e) => e,
            };
        }
    }
}
impl<'a, T, R> Drop for Up<'a, T, R> {
    fn drop(&mut self) {
        self.inner.lock.fetch_sub(UPGRADED, Ordering::AcqRel);
    }
}
impl<'a, T, R> Drop for Wr<'a, T, R> {
    fn drop(&mut self) {
        self.inner.lock.fetch_and(!(WRITER | UPGRADED), Ordering::Release);
    }
}

fn pop(l: &RwLock<Option<Vec<u32>>>) -> Option<u32> {
    let g = l.up();
    if unsafe { (*g.data).is_none() } {
        return None;
    }
    let w = g.upgrade();
    unsafe { (*w.data).as_mut().unwrap().pop() }
}

// BlockPool::pop: the upgradeable guard is moved on one branch only, with early returns.
fn pop2(head: &RwLock<Option<Vec<u32>>>, global: &RwLock<Vec<Vec<u32>>>) -> Option<u32> {
    let h = head.up();
    if let Some(b) = unsafe { (*h.data).as_ref() }.and_then(|q| q.last().copied()) {
        let w = h.upgrade();
        unsafe { (*w.data).as_mut().unwrap().pop() };
        return Some(b);
    }
    let g = global.up().upgrade();
    let mut blocks = unsafe { (*g.data).pop() }?;
    let b = blocks.pop().unwrap();
    if !blocks.is_empty() {
        let w = h.upgrade();
        unsafe { *w.data = Some(blocks) };
    }
    Some(b)
}

fn main() {
    let l: RwLock<Option<Vec<u32>>> = RwLock::new(Some(vec![1, 2, 3]));
    let mut got = Vec::new();
    for _ in 0..4 {
        got.push(pop(&l));
        got.push(Some(l.lock.load(Ordering::Relaxed) as u32));
    }
    let e: RwLock<Option<Vec<u32>>> = RwLock::new(None);
    println!("{:?} {:?} {}", got, pop(&e), e.lock.load(Ordering::Relaxed));
    let g: RwLock<Vec<Vec<u32>>> = RwLock::new(vec![vec![7], vec![5, 6]]);
    let mut out = Vec::new();
    for _ in 0..5 {
        out.push(pop2(&e, &g));
    }
    println!("{:?} {} {}", out, e.lock.load(Ordering::Relaxed), g.lock.load(Ordering::Relaxed));
}
