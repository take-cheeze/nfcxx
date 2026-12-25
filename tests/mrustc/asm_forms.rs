// The operand forms of asm! (scripts/monomir-asm.rb). rustc prints the same.
use std::arch::asm;

static COUNTER: u64 = 77;

extern "C" fn triple(x: u64) -> u64 { x * 3 }

#[inline(never)]
fn split(x: u64) -> (u64, u32) {
    // one register read from one place and written to another, and a 32-bit value
    let (hi, lo): (u64, u32);
    unsafe {
        asm!("shr {0}, 32", inout(reg) x => hi, options(pure, nomem, nostack));
        asm!("mov {0:e}, {1:e}", lateout(reg) lo, in(reg) x);
    }
    (hi, lo)
}

#[inline(never)]
fn swap_bytes(mut x: u16) -> u16 {
    unsafe { asm!("xchg {0:l}, {0:h}", inout(reg_abcd) x) };
    x
}

#[inline(never)]
fn bytes(a: u8, b: i8) -> (u8, i8) {
    let mut c = a;
    let mut d = b;
    unsafe { asm!("add {0}, 1", "neg {1}", inout(reg_byte) c, inout(reg_byte) d) };
    (c, d)
}

#[inline(never)]
fn floats(a: f64, b: f32) -> (f64, f32, u64) {
    let mut x = a;
    let y: f32;
    let bits: u64;
    unsafe {
        asm!("addsd {0}, {0}", inout(xmm_reg) x);
        asm!("sqrtss {0}, {1}", out(xmm_reg) y, in(xmm_reg) b);
        asm!("movq {0}, xmm3", out(reg) bits, in("xmm3") a);
    }
    (x, y, bits)
}

#[inline(never)]
fn high(a: u64, b: u64, c: u64) -> u64 {
    // the registers that have a number, a discarded one, and one that is overwritten
    let mut r = a;
    unsafe {
        asm!("mov r11, r9", "imul r11, r10", "add r8, r11", "mov r15, -1", "xor ecx, ecx",
             inout("r8") r, in("r9") b, in("r10") c, out("r11") _, out("r15") _, out("ecx") _)
    };
    r
}

#[inline(never)]
fn constants(x: u32) -> u32 {
    let mut y = x;
    unsafe {
        asm!("add {0:e}, {1}", "shl {0:e}, {2}", inout(reg) y, const 40 + 2, const 1u8);
        asm!("addl ${1}, {0:e}", inout(reg) y, const 5, options(att_syntax));
        asm!("subl $3, {0:e}", "/* 100% */", inout(reg) y, options(att_syntax));
    }
    y
}

#[inline(never)]
fn symbols(x: u64) -> (u64, u64) {
    let (loaded, called): (u64, u64);
    unsafe {
        asm!("mov {0}, qword ptr [rip + {1}]", out(reg) loaded, sym COUNTER);
        asm!("call {0}", sym triple, inout("rdi") x => _, lateout("rax") called,
             out("rcx") _, out("rdx") _, out("rsi") _, out("r8") _, out("r9") _, out("r10") _, out("r11") _);
    }
    (loaded, called)
}

#[inline(never)]
fn sum(data: &[u32]) -> u64 {
    // a loop with a label, and memory read through a pointer
    let mut total = 0u64;
    if !data.is_empty() {
        unsafe {
            asm!("2:", "mov {t:e}, dword ptr [{p}]", "add {s}, {t}", "add {p}, 4", "dec {n}", "jnz 2b",
                 p = inout(reg) data.as_ptr() => _, n = inout(reg) data.len() => _, t = out(reg) _, s = inout(reg) total)
        };
    }
    total
}

#[inline(never)]
fn getpid() -> i64 {
    let r: i64;
    unsafe { asm!("syscall", inlateout("rax") 39i64 => r, out("rcx") _, out("r11") _, options(nostack)) };
    r
}

#[inline(never)]
fn stack(x: u64) -> u64 {
    let y: u64;
    unsafe { asm!("push {0}", "pop {1}", "lea {1}, [{1} + {1}*2 + 1]", in(reg) x, out(reg) y) };
    y
}

struct Holder { a: u32, b: [u64; 2] }

#[inline(never)]
fn places(h: &mut Holder, i: usize) {
    // operands that are fields and elements behind a reference, and a branch on what the statement wrote
    unsafe { asm!("add {0:e}, {1:e}", inout(reg) h.a, in(reg) h.b[i]) };
    let mut flag = false as u8;
    unsafe { asm!("cmp {0}, 10", "seta {1}", in(reg) h.b[i], inout(reg_byte) flag) };
    if flag != 0 { h.b[i] = 1000 } else { h.b[i] += 1 }
}

#[inline(never)]
fn rounds(n: u32) -> u64 {
    // known values on both sides of a statement that changes one of them
    let mut x = 1u64;
    let mut i = 0;
    while i < n {
        let before = x;
        unsafe { asm!("rol {0}, 3", inout(reg) x) };
        x ^= before + i as u64;
        i += 1;
    }
    x
}

fn main() {
    println!("{:?} {:#x}", split(0x1234_5678_9abc_def0), swap_bytes(0x12ab));
    println!("{:?} {:?}", bytes(255, -7), floats(1.25, 2.25));
    println!("{} {} {:?}", high(5, 6, 7), constants(1), symbols(14));
    println!("{} {} {}", sum(&[1, 2, 3, 0xffff_ffff]), sum(&[]), getpid() == std::process::id() as i64);
    let mut h = Holder { a: 7, b: [9, 11] };
    places(&mut h, 0);
    places(&mut h, 1);
    println!("{} {} {:?} {:#x}", stack(5), h.a, h.b, rounds(20));
}
