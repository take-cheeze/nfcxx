// The tc context (struct __sk_buff of a sched_cls program): data is at offset 76 and data_end at 80, after 19
// unsigned words. The test run passes 64 bytes and the packet is all of them (no header is stripped), so the
// packet starts at byte 0 of the buffer and has 64 bytes.
struct SkBuff {
  unsigned len, pkt_type, mark;
  unsigned pad[16];
  unsigned data;
  unsigned data_end;
};

// The bounds check the verifier needs before the first byte is read.
extern "C" int pkt_prog(const SkBuff *ctx) {
  const unsigned char *d = (const unsigned char *)(unsigned long)ctx->data;
  const unsigned char *e = (const unsigned char *)(unsigned long)ctx->data_end;
  if (d + 4 > e) return -1;
  return d[0] * 1000 + d[1] * 100 + d[2] * 10 + d[3];
}
