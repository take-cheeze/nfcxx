// The same tc context. The packet has 64 bytes, so the check for 65 fails and the program returns -1 without reading.
struct SkBuff {
  unsigned len, pkt_type, mark;
  unsigned pad[16];
  unsigned data;
  unsigned data_end;
};

extern "C" int pkt_prog(const SkBuff *ctx) {
  const unsigned char *d = (const unsigned char *)(unsigned long)ctx->data;
  const unsigned char *e = (const unsigned char *)(unsigned long)ctx->data_end;
  if (d + 65 > e) return -1;
  return d[64];
}
