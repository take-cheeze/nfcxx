// An XDP program: the context is struct xdp_md (data at 0, data_end at 4). A first packet byte of 0x11 passes
// (XDP_PASS, 2); any other byte is dropped (XDP_DROP, 1). An empty packet is dropped too.
struct XdpMd {
  unsigned data;
  unsigned data_end;
  unsigned data_meta;
};

extern "C" int xdp_prog(const XdpMd *ctx) {
  const unsigned char *d = (const unsigned char *)(unsigned long)ctx->data;
  const unsigned char *e = (const unsigned char *)(unsigned long)ctx->data_end;
  if (d + 1 > e) return 1;
  return d[0] == 0x11 ? 2 : 1;
}
