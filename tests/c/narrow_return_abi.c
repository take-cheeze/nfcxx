// EXPECT: 42
// GCC: narrow_return_abi_gcc.c
// A call's char, short or bool result from gcc's code is its low bits only (narrow_return_abi_gcc.c leaves the rest
// of %eax set): the caller extends it (mrustc's C returns Rust's u8 and bool so, from the gcc-built std)
// X86-ONLY: the callees are x86-64 assembly
unsigned char g_u8(void);
signed char g_s8(void);
unsigned short g_u16(void);
short g_s16(void);
_Bool g_bool(void);
int main(void) {
  int r = 0;
  if (g_u8() != 5) r |= 1;
  if (g_s8() != -2) r |= 2;
  if (g_u16() != 7) r |= 4;
  if (g_s16() != -3) r |= 8;
  if (g_bool()) r |= 16;
  if (!(g_u8() == 5 && !g_bool())) r |= 32;
  return r == 0 ? 42 : r;
}
