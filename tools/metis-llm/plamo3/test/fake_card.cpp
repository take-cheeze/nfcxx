// A card for test/run.sh: the runtime's calls plamo3_serve.cpp makes and card_dma.cpp's, over memory of this process. Its
// "layers" are small fixed projections with the real model's interface: the host's attention output changes h, h gives the
// next qkv, the last h the head's lane maxima. So a token depends on every earlier one of its sequence, through the host's
// KV cache, and on nothing else; run.sh checks that batching, shared prefixes and moved sequences do not change any.
#include <errno.h>
#include <immintrin.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>
#include <vector>

#include "axruntime/axruntime.h"

namespace {
// model.rb's model
constexpr int R = 8, C = 2, GROUPS = 2, LAYERS = 3, H = 64, NH = 2, NKV = 1, HD = 32, GB = 2, V = 512;
constexpr int KO = NH * HD, NQ = (NH + 2 * NKV) * HD, LANES = V / C / GB;
constexpr size_t ATT = 0, OUT = 4096, B = 8192, AREA = 16384;  // each group's buffers
constexpr uint64_t POOL = 0x12340000;
char ddr[GROUPS * AREA];
thread_local size_t watch_size;
thread_local uint64_t watch_phy;

float get(const char *p, int i) { return _cvtsh_ss(((const uint16_t *)p)[i]); }
void put(char *p, int i, float v) { ((uint16_t *)p)[i] = _cvtss_sh(v, 0); }
int weight(int k, int n, int salt) { return (k * 31 + n * 17 + k * n * 7 + (k ^ n) * salt) % 251 - 125; }

void qkv(char *g, int layer) {
  for (int r = 0; r < R; ++r)
    for (int n = 0; n < NQ; ++n) {
      float s = 0;
      for (int k = 0; k < H; ++k) s += get(g + B, r * H + k) * weight(k, n, 3 + layer);
      put(g + OUT, (n / (NQ / C) * R + r) * (NQ / C) + n % (NQ / C), s * 0.01f);
    }
}
void add_attention(char *g, int layer) {
  const int8_t *a = (const int8_t *)g + ATT;
  for (int r = 0; r < R; ++r)
    for (int k = 0; k < H; ++k) {
      float s = 0;
      for (int i = 0; i < KO; ++i) s += (a[2 * r * KO + i] + a[(2 * r + 1) * KO + i] / 254.0f) * weight(i, k, 11 + layer);
      put(g + B, r * H + k, std::tanh(0.5f * get(g + B, r * H + k) + s * 2e-4f));
    }
}
void gmax(char *g) {
  for (int r = 0; r < R; ++r)
    for (int c = 0; c < C; ++c)
      for (int e = 0; e < LANES; ++e) {
        float m = -INFINITY;
        for (int b = 0; b < GB; ++b) {
          int col = c * (V / C) + e / 64 * GB * 64 + e % 64 + b * 64;
          float s = 0;
          for (int k = 0; k < H; ++k) s += get(g + B, r * H + k) * weight(k, col, 5);
          m = std::max(m, s);
        }
        put(g + OUT, (c * R + r) * LANES + e, m * 0.1f);
      }
}
int object;
}  // namespace

extern "C" {
axrContext *axr_create_context(void) { return (axrContext *)&object; }
void axr_destroy(axrObject *) {}
const char *axr_last_error_string(const axrObject *) { return "fake card"; }
const char *axr_error_string(axrResult) { return "error"; }
size_t axr_list_devices(axrContext *, axrDeviceInfo **d) {
  static axrDeviceInfo i;
  return *d = &i, 1;
}
axrConnection *axr_device_connect(axrContext *, const axrDeviceInfo *, size_t, axrProperties *) {
  return (axrConnection *)&object;
}
axrModel *axr_load_model(axrContext *, const char *) { return (axrModel *)&object; }
axrProperties *axr_create_properties(axrContext *, const char *) { return (axrProperties *)&object; }
axrModelInstance *axr_load_model_instance(axrConnection *, axrModel *, axrProperties *) { return (axrModelInstance *)&object; }

axrResult axr_run_graph_model_instance(axrModelInstance *, const char *name, axrArgument *in, size_t nin, axrArgument *,
                                       size_t) {
  std::string s = name;
  int group = s.back() - '0';
  if (group < 0 || group >= GROUPS) return AXR_ERROR_UNKNOWN;
  char *g = ddr + group * AREA;
  if (s.compare(0, 7, "start_g") == 0) {
    if (nin != 1 || in->size != R * H * 2) return AXR_ERROR_UNKNOWN;
    if (pread(in->fd, g + B, in->size, 0) != (ssize_t)in->size) return AXR_ERROR_UNKNOWN;
    if (watch_size == in->size) watch_phy = POOL + group * AREA + B;
    qkv(g, 0);
  } else {
    int layer = s[1] - '0';
    if (nin || s[0] != 'l' || layer < 0 || layer >= LAYERS) return AXR_ERROR_UNKNOWN;
    add_attention(g, layer);
    layer + 1 < LAYERS ? qkv(g, layer + 1) : gmax(g);
  }
  static std::atomic<unsigned> calls;
  usleep(calls++ * 7919 % 300);  // the groups' order varies
  return AXR_SUCCESS;
}

int cd_watch(size_t size) { return watch_size = size, watch_phy = 0, 1; }
uint64_t cd_watched() { return watch_size = 0, watch_phy; }
int cd_device(char *path, size_t) { return strcpy(path, "fake"), 1; }
int cd_alloc(size_t size) {
  int fd = memfd_create("dmabuf", MFD_CLOEXEC);
  return fd < 0 || ftruncate(fd, size) ? -errno : fd;
}
int cd_open(const char *, int dmabuf) { return dup(dmabuf); }
int cd_xfer(int fd, uint64_t phy, size_t size, int write) {
  if (phy < POOL || phy + size > POOL + sizeof ddr) return -EFAULT;
  char *p = ddr + (phy - POOL);
  return (write ? pread(fd, p, size, 0) : pwrite(fd, p, size, 0)) == (ssize_t)size ? 0 : -EIO;
}
}
