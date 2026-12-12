// EXPECT: 42
// An exception thrown through a function written in assembly (tests/qbe-mir/cases.sh): a file-scope asm function with
// .cfi_* directives that calls a C++ function which throws. qbemir has the system's assembler make an object of the
// text and loads it in process; the object's .eh_frame is loaded and registered with the unwinder too, so the throw
// unwinds through the asm frame to the catch (without it the unwinder finds no frame there and std::terminate aborts).
#include <stdexcept>

static int cleanups;

struct D {
  ~D() { ++cleanups; }
};

extern "C" __attribute__((noinline)) void cfi_thrower(int v) {
  D d;
  if (v > 0)
    throw std::runtime_error("deep");
}

// rbx is callee-saved and kept across the call: the unwinder restores it from the CFI, and C++ code after the catch
// must find its own value there
extern "C" void cfi_asm_call(int);
asm(".text\n"
    ".globl cfi_asm_call\n"
    ".type cfi_asm_call, @function\n"
    "cfi_asm_call:\n"
    "\t.cfi_startproc\n"
    "\tpushq %rbx\n"
    "\t.cfi_def_cfa_offset 16\n"
    "\t.cfi_offset %rbx, -16\n"
    "\tsubq $32, %rsp\n"
    "\t.cfi_def_cfa_offset 48\n"
    "\tmovl %edi, %ebx\n"
    "\tcall cfi_thrower\n"
    "\taddq $32, %rsp\n"
    "\t.cfi_def_cfa_offset 16\n"
    "\tpopq %rbx\n"
    "\t.cfi_def_cfa_offset 8\n"
    "\tret\n"
    "\t.cfi_endproc\n"
    ".size cfi_asm_call, .-cfi_asm_call\n");

__attribute__((noinline)) int through(int v) {
  D d;
  cfi_asm_call(v);
  return 1;
}

int main() {
  int got = 0;
  for (int i = 0; i < 100; i++) {
    try {
      through(i + 1);
    } catch (const std::runtime_error &) {
      got++;
    }
  }
  if (got != 100)
    return 1;
  if (cleanups != 200)
    return 2;
  try {
    through(0);   // no throw: a normal return through the asm function
  } catch (...) {
    return 3;
  }
  return cleanups == 202 ? 42 : 4;
}
