// No bounds check: the emitter accepts it (the IR is the same shape as cpp_pkt_bytes), and the kernel verifier must
// reject the packet read ("invalid access to packet").
struct SkBuff {
  unsigned len, pkt_type, mark;
  unsigned pad[16];
  unsigned data;
  unsigned data_end;
};

extern "C" int pkt_prog(const SkBuff *ctx) {
  const unsigned char *d = (const unsigned char *)(unsigned long)ctx->data;
  return d[0];
}
