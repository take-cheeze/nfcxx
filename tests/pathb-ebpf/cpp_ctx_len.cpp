// The first three fields of the socket filter's context, struct __sk_buff, in the same layout.
struct SkBuff {
  unsigned len;
  unsigned pkt_type;
  unsigned mark;
};

// The entry takes the context. The test run passes 64 bytes, and the kernel strips the 14-byte Ethernet header, so
// len is 50 and this returns 101.
extern "C" int ctx_prog(const SkBuff *ctx) { return (int)(ctx->len * 2u + 1u); }
