// pathb-dump --nsw (NFCXX_IR_NSW=1, the CUDA device pass): which + - * are nadd, nsub, nmul (be/nfcxx_ir.c ir_nsw_op).
int marks(int a, int b, unsigned u, short s, long l, unsigned short us, long long ll) {
  int r = a + b;               // nadd
  r = r * a - 3;               // nmul, nsub
  r += b;                      // nadd
  r++;                         // nadd
  --r;                         // nsub
  unsigned v = u + 1u;         // wadd: unsigned
  v *= 3u;                     // wmul: unsigned
  int c = (int)u + 1;          // wadd: an operand converted from an unsigned type as wide
  int d = (int)(u * 3u) * 2;   // wmul unsigned, then wmul (the conversion again)
  s++;                         // wadd short: a short's ++ wraps in the conversion back
  short t = s + s;             // nadd int: the promoted shorts' sum is an int's
  long m = l * 2 + ll;         // nmul long, nadd long long
  int e = us * us;             // nmul int: the promoted unsigned shorts are ints
  int g = a + (int)us;         // nadd: a narrower unsigned type converts to its value
  return r + (int)v + c + d + t + (int)m + e + g;
}
