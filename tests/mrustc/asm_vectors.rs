// asm! with vectors, MaybeUninit, clobber_abi and options(raw). rustc prints the same.
use std::arch::{asm, x86_64::{__m128, __m128i, __m256i}};
use std::mem::{transmute, MaybeUninit};

#[inline(never)]
fn twice(mut v: __m128i) -> __m128i {
    unsafe { asm!("paddd {0}, {0}", inout(xmm_reg) v) };
    v
}

#[inline(never)]
fn mix(a: __m128, b: __m128, scale: f32) -> (__m128, f32) {
    // vectors, a scalar in a vector register and a named register in one statement
    let r: __m128;
    let first: f32;
    unsafe {
        asm!("shufps {s}, {s}, 0", "movaps {r}, xmm5", "mulps {r}, {s}", "addps {r}, {b}", "movaps {f}, {r}",
             s = inout(xmm_reg) scale => _, r = out(xmm_reg) r, in("xmm5") a, b = in(xmm_reg) b, f = out(xmm_reg) first)
    };
    (r, first)
}

#[inline(never)]
fn uninit(x: u32) -> u64 {
    let mut out = MaybeUninit::<u64>::uninit();
    let small = MaybeUninit::new(x);
    unsafe {
        asm!("lea {0}, [{1} + {1}*4]", out(reg) out, in(reg) x as u64);
        asm!("add {0:e}, {1:e}", inout(reg) out, in(reg) small);
        out.assume_init()
    }
}

#[target_feature(enable = "avx2")]
unsafe fn wide(a: [u64; 4], b: [u64; 4]) -> [u64; 4] {
    let (x, y): (__m256i, __m256i) = unsafe { (transmute(a), transmute(b)) };
    let mut z = x;
    let low: __m128i;
    unsafe {
        asm!("vpaddq {0}, {0}, {1}", "vextracti128 {2:x}, {0:y}, 1", "vpxor {0:x}, {0:x}, {2}", inout(ymm_reg) z, in(ymm_reg) y, out(xmm_reg) low);
        asm!("vzeroupper", options(nostack));
    }
    let low: [u64; 2] = unsafe { transmute(low) };
    let z: [u64; 4] = unsafe { transmute(z) };
    [z[0], z[1], low[0], low[1]]
}

extern "C" fn callee(a: u64, b: u64) -> u64 { a * 100 + b }

#[inline(never)]
fn abi(a: u64, b: u64, keep: u64) -> (u64, u64) {
    // the values that live across the call are not in the registers that it changes
    let r: u64;
    let held = keep.wrapping_mul(3);
    unsafe { asm!("call {f}", f = sym callee, in("rdi") a, in("rsi") b, lateout("rax") r, clobber_abi("C")) };
    (r, held + a + b)
}

#[inline(never)]
fn raw() -> u32 {
    let r: u32;
    unsafe { asm!("mov eax, 5 /* {not an operand} */", out("eax") r, options(raw)) };
    r
}

fn main() {
    let v: [u32; 4] = unsafe { transmute(twice(transmute([1u32, 2, 3, u32::MAX]))) };
    let (m, first) = mix(unsafe { transmute([1.0f32, 2.0, 3.0, 4.0]) }, unsafe { transmute([0.5f32; 4]) }, 10.0);
    let m: [f32; 4] = unsafe { transmute(m) };
    println!("{:?} {:?} {}", v, m, first);
    println!("{} {:?} {}", uninit(7), abi(3, 4, 5), raw());
    println!("{}", !std::is_x86_feature_detected!("avx2")
        || unsafe { wide([1, 2, 3, 4], [10, 20, 30, 40]) } == [11 ^ 33, 22 ^ 44, 33, 44]);
}
