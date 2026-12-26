// The host's side of the weights: tensors of a safetensors file, mapped, and their quantization to groups of 32 with one scale each.
#include "engine.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

static float half_to_float(uint16_t h) {
  const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16, e = h >> 10 & 31u, m = h & 1023u;
  if (e == 0) return std::copysign(static_cast<float>(m) * 0x1p-24f, sign ? -1.0f : 1.0f);
  const uint32_t u = sign | (e == 31 ? 0x7f800000u : (e + 112u) << 23) | m << 13;
  float f;
  std::memcpy(&f, &u, 4);
  return f;
}
static float from_upper(uint16_t h) {
  const uint32_t u = static_cast<uint32_t>(h) << 16;
  float f;
  std::memcpy(&f, &u, 4);
  return f;
}
static uint16_t to_upper(float f) {   // to the nearest
  uint32_t u;
  std::memcpy(&u, &f, 4);
  return static_cast<uint16_t>((u + 0x7fffu + (u >> 16 & 1u)) >> 16);
}

const char *nfcllm_map(Tensor *t, const char *path, uint64_t offset, int dtype, int rows, int cols) {
  *t = Tensor{};
  if (dtype < kBF16 || dtype > kF32 || rows < 1 || cols < 1) return "a tensor of a type or shape that is not supported";
  const int fd = open(path, O_RDONLY);
  if (fd < 0) return std::strerror(errno);
  struct stat st;
  const uint64_t size = static_cast<uint64_t>(rows) * static_cast<uint64_t>(cols) * (dtype == kF32 ? 4 : 2);
  if (fstat(fd, &st) != 0 || offset > static_cast<uint64_t>(st.st_size) || size > static_cast<uint64_t>(st.st_size) - offset) {
    close(fd);
    return "a tensor that ends after its file";
  }
  const uint64_t page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE)), start = offset / page * page;
  void *p = mmap(nullptr, offset - start + size, PROT_READ, MAP_PRIVATE, fd, static_cast<off_t>(start));
  close(fd);
  if (p == MAP_FAILED) return std::strerror(errno);
  *t = Tensor{p, offset - start + size, static_cast<const unsigned char *>(p) + (offset - start), dtype, rows, cols};
  return nullptr;
}
void nfcllm_unmap(Tensor *t) {
  if (t->map) munmap(t->map, t->map_size);
  *t = Tensor{};
}

void nfcllm_row(const Tensor *t, int row, float *out) {
  const size_t n = static_cast<size_t>(t->cols), at = static_cast<size_t>(row) * n;
  if (t->dtype == kF32) { std::memcpy(out, t->data + at * 4, n * 4); return; }
  for (size_t i = 0; i < n; i++) {
    uint16_t h;
    std::memcpy(&h, t->data + (at + i) * 2, 2);
    out[i] = t->dtype == kBF16 ? from_upper(h) : half_to_float(h);
  }
}

// 4 bits: the value that is the farthest from 0 is -8 scales, as in ggml's Q4_0. 8 bits: it is 127 or -127.
static uint16_t pack_group(const float *v, int bits, uint32_t *codes) {
  float peak = 0;
  for (int i = 0; i < kGroup; i++) if (std::fabs(v[i]) > std::fabs(peak)) peak = v[i];
  const uint16_t upper = to_upper(bits == 4 ? peak / -8.0f : std::fabs(peak) / 127.0f);
  const float scale = from_upper(upper), inverse = scale != 0 ? 1.0f / scale : 0.0f;
  const int low = bits == 4 ? -8 : -128, high = bits == 4 ? 7 : 127, per_word = 32 / bits;
  for (int i = 0; i < kGroup; i += per_word) {
    uint32_t w = 0;
    for (int j = 0; j < per_word; j++) {
      const int q = std::clamp(static_cast<int>(std::lrint(v[i + j] * inverse)), low, high);
      w |= static_cast<uint32_t>(q - low) << (j * bits);
    }
    codes[i / per_word] = w;
  }
  return upper;
}

void nfcllm_pack(const Tensor *t, Packed *p) {
  const size_t words = static_cast<size_t>(p->bits), groups = static_cast<size_t>(p->groups);   // words of a group: bits * 32 / 32
  std::atomic<int> next{0};
  auto work = [&] {
    std::vector<float> row(static_cast<size_t>(padded(p->cols)), 0.0f);
    for (int tile; (tile = next++) < p->tiles;) {
      for (int r = 0; r < kTile; r++) {
        const int from = tile * kTile + r;
        if (from < p->rows) nfcllm_row(t, from, row.data());
        else std::fill(row.begin(), row.end(), 0.0f);
        for (size_t g = 0; g < groups; g++) {
          const size_t at = (static_cast<size_t>(tile) * groups + g) * kTile + static_cast<size_t>(r);
          p->scales[at] = pack_group(row.data() + g * kGroup, p->bits, p->codes + at * words);
        }
      }
    }
  };
  std::vector<std::thread> threads;
  for (unsigned i = 1; i < std::max(1u, std::thread::hardware_concurrency()); i++) threads.emplace_back(work);
  work();
  for (auto &th : threads) th.join();
}
