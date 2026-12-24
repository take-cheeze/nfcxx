// asm! in a generic function, in one that is inlined, without a return, with nine operands and with pointers. It exits with 17.
use std::arch::asm;
trait Op { const N: u32; fn name() -> &'static str; }
struct A; struct B;
impl Op for A { const N: u32 = 3; fn name() -> &'static str { "a" } }
impl Op for B { const N: u32 = 7; fn name() -> &'static str { "b" } }
#[inline(always)]
fn shift<T: Op>(x: u64) -> u64 { let mut y = x; unsafe { asm!("shl {0}, {1}", inout(reg) y, const T::N) }; y }
fn finish(code: i32) -> ! { unsafe { asm!("mov eax, 231", "syscall", in("edi") code, options(noreturn)) } }
#[inline(always)]
fn small(x: &mut u32) { unsafe { asm!("add dword ptr [{}], 5", in(reg) x) } }
fn cpuid(leaf: u32) -> (u32, u32) {
    let a: u32; let b: u32;
    unsafe { asm!("push rbx", "cpuid", "mov {0:e}, ebx", "pop rbx", out(reg) b, inout("eax") leaf => a, out("ecx") _, out("edx") _) };
    (a, b)
}
fn fence() { unsafe { asm!("mfence", options(nostack, preserves_flags)) } }
fn many(a: u64, b: u64, c: u64, d: u64, e: u64, f: u64, g: u64, h: u64) -> u64 {
    let r: u64;
    unsafe { asm!("lea {r}, [{0} + {1}*2]", "add {r}, {2}", "xor {r}, {3}", "add {r}, {4}", "sub {r}, {5}", "add {r}, {6}", "xor {r}, {7}",
        in(reg) a, in(reg) b, in(reg) c, in(reg) d, in(reg) e, in(reg) f, in(reg) g, in(reg) h, r = out(reg) r) };
    r
}
fn ptrs(p: *const u8, f: fn(u64) -> u64) -> (*const u8, u64) {
    let q: *const u8; let r: u64;
    unsafe { asm!("lea {0}, [{1} + 2]", out(reg) q, in(reg) p); asm!("mov {0}, {1}", out(reg) r, in(reg) f) };
    (q, (r == f as usize as u64) as u64)
}
fn main() {
    println!("{} {} {}{}", shift::<A>(5), shift::<B>(5), A::name(), B::name());
    let mut t = 0; for i in 0..4 { t += i; small(&mut t); } println!("{}", t);
    println!("{} {}", cpuid(0).0 > 0, cpuid(0).1 != 0); fence();
    println!("{}", many(1, 2, 3, 4, 5, 6, 7, 8));
    let s = b"abcd"; let (q, same) = ptrs(s.as_ptr(), |x| x + 1); println!("{} {}", unsafe { *q }, same);
    println!("{}", std::is_x86_feature_detected!("sse2"));
    let r = std::panic::catch_unwind(|| 1).is_ok(); println!("{}", r);
    use std::io::Write; std::io::stdout().flush().unwrap();
    finish(17)
}
