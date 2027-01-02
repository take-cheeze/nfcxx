// The tc context: data at offset 76 and data_end at 80. The test run's packet is the 64 bytes passed.
struct SkBuff {
  unsigned len, pkt_type, mark;
  unsigned pad[16];
  unsigned data;
  unsigned data_end;
};

// Sums the first 16 packet bytes, with a bounds check in the loop: the index is a register, not a constant.
extern "C" int pkt_sum(const SkBuff *ctx) {
  const unsigned char *d = (const unsigned char *)(unsigned long)ctx->data;
  const unsigned char *e = (const unsigned char *)(unsigned long)ctx->data_end;
  unsigned s = 0;
  for (int i = 0; i < 16; ++i) {
    if (d + i + 1 > e) break;  // one byte at d + i must lie before data_end
    s += d[i];
  }
  return (int)s;
}
