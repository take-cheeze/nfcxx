// rustc: ok
// nfcxx: ok
// Methods that call other methods on self, which reach what self.r refers to.
struct S { x: i32, y: i32 }
struct W<'a> { r: &'a mut S, n: i32 }
impl<'a> W<'a> { fn bump(&mut self) { self.n += 1; } fn put(&mut self, v: i32) { self.r.x = v; } fn get(&self) -> i32 { self.r.x + self.n } fn run(&mut self) -> i32 { self.bump(); self.put(3); self.bump(); self.get() } }

fn main() {
let mut s = S{x:1,y:2}; let mut w = W{r:&mut s,n:0}; println!("{}", w.run()); println!("{}", s.x);
}
