// A kprobe program: the context is struct pt_regs (x86-64). rdi, the first argument, is field 14 (byte offset 112).
// This kernel's test run does not take kprobe programs, so the suite checks only that the verifier accepts this.
struct PtRegs {
  unsigned long long r15, r14, r13, r12, rbp, rbx, r11, r10, r9, r8, rax, rcx, rdx, rsi, rdi, orig_rax, rip, cs,
      eflags, rsp, ss;
};

extern "C" int kprobe_arg(const PtRegs *ctx) { return (int)(ctx->rdi & 0xffu); }
