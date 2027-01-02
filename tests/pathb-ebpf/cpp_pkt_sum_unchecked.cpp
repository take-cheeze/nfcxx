// The same loop with the bounds check left out: the emitter accepts it and the verifier must reject it.
struct SkBuff {
  unsigned len, pkt_type, mark;
  unsigned pad[16];
  unsigned data;
  unsigned data_end;
};

extern "C" int pkt_sum(const SkBuff *ctx) {
  const unsigned char *d = (const unsigned char *)(unsigned long)ctx->data;
  unsigned s = 0;
  for (int i = 0; i < 16; ++i) s += d[i];
  return (int)s;
}
