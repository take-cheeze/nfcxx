// PLaMo 3 on the Metis without Python: `plamo3_hybrid.py run` on a `fused_build.py --host-io` model as one program on the
// SDK's C runtime (libaxruntime). Greedy decoding with continuous batching: every pass carries the card's rows, first a token
// for each decoding sequence, the rest prompt tokens; the model's groups of sequences are a thread each, so one group's host
// half (host_kernels.cpp) and transfers (card_dma.cpp) run beside another's kernels.
//
//   plamo3_serve run PACKED MODEL.axm EVAL.jsonl [--dump OUT.json]    {"ids": [..], "ref": [..]} a line: speed, agreement
//   plamo3_serve serve PACKED MODEL.axm [--port 39506]                an onnx-remote worker (README.md): op `generate`
//   both: [--slots 576] [--workers 3] [--ctx 256]
//   plamo3_serve ask HOST:PORT EVAL.jsonl [--clients 1] [--dump OUT.json]
//                                                the same through a worker, the lines dealt to so many connections
//
// PACKED: `plamo3_hybrid.py pack-gptq`'s directory; head.qT.npy (the head's weights a column contiguous) is made if missing.
#include <fcntl.h>
#include <immintrin.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "axruntime/axruntime.h"
#include "remote_transport.h"

// Exported by libaxruntime.so, not in its header (the SDK's Python runtime calls it): a named graph of a "graph" model.
extern "C" axrResult axr_run_graph_model_instance(axrModelInstance *, const char *, axrArgument *, size_t, axrArgument *,
                                                  size_t);
// host_kernels.cpp, card_dma.cpp
extern "C" {
struct AttArgs {
  const uint16_t *qkv;
  const float *scale, *nq, *nk, *cos, *sin;
  uint16_t *K, *V;
  const int32_t *slot, *pos;
  int8_t *out;
  int32_t n, rows, cores, nh, nkv, hd, ctx;
  float lo;
};
void hk_threads(int n);
void hk_attention(const AttArgs *);
void hk_rescore(const int8_t *W, const float *s, const float *x, int n, int K, const int64_t *cols, const int64_t *at,
                int64_t *ids);
int cd_watch(size_t size);
uint64_t cd_watched();
int cd_device(char *path, size_t size);
int cd_alloc(size_t size);
int cd_open(const char *dev, int dmabuf);
int cd_xfer(int fd, uint64_t phy, size_t size, int write);
}

namespace {

constexpr float OUT_SCALE = 1.0f / 4096, SPLIT_LO = 254.0f, EPS = 1e-6f;  // metis_gemm.py, layer_kernels.py
constexpr int BLOCK = 64;                                                 // columns a block
using Clock = std::chrono::steady_clock;
double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }
bool stop_token(int t) { return t == 1 || t == 16; }  // <|plamo:bos|>, <|plamo:tag|>

[[noreturn]] void fail(const std::string &m) { throw std::runtime_error(m); }
void need(bool ok, const std::string &m) {
  if (!ok) fail(m);
}

// ---- files

struct Json {
  enum Kind { Null, Bool, Num, Str, Arr, Obj } kind = Null;
  double num = 0;
  std::string str;
  std::vector<Json> arr;
  std::map<std::string, Json> obj;

  bool has(const std::string &k) const { return kind == Obj && obj.count(k); }
  const Json &operator[](const std::string &k) const {
    need(has(k), "json: no \"" + k + "\"");
    return obj.at(k);
  }
  bool truthy(const std::string &k) const { return has(k) && obj.at(k).kind != Null && obj.at(k).num != 0; }
  double d() const {
    need(kind == Num, "json: not a number");
    return num;
  }
  int64_t i() const { return (int64_t)d(); }
  std::vector<int32_t> ints() const {
    need(kind == Arr, "json: not an array");
    std::vector<int32_t> r;
    for (const Json &j : arr) r.push_back((int32_t)j.i());
    return r;
  }
  static Json parse(const std::string &s) {
    size_t p = 0;
    Json j = value(s, p, 0);
    space(s, p);
    need(p == s.size(), "json: text after the value");
    return j;
  }

 private:
  static void space(const std::string &s, size_t &p) {
    while (p < s.size() && strchr(" \t\r\n", s[p])) ++p;
  }
  static char peek(const std::string &s, size_t &p) {
    space(s, p);
    need(p < s.size(), "json: cut short");
    return s[p];
  }
  static std::string text(const std::string &s, size_t &p) {
    std::string r;
    for (++p; p < s.size() && s[p] != '"'; ++p) {
      if (s[p] == '\\') {  // kept as it is: no key or value used here has an escape
        r += s[p++];
        need(p < s.size(), "json: cut short");
      }
      r += s[p];
    }
    need(p < s.size(), "json: cut short");
    ++p;
    return r;
  }
  static Json value(const std::string &s, size_t &p, int depth) {
    need(depth < 64, "json: too deep");
    Json j;
    char c = peek(s, p);
    if (c == '{' || c == '[') {
      char end = c == '{' ? '}' : ']';
      j.kind = c == '{' ? Obj : Arr;
      ++p;
      if (peek(s, p) == end) return ++p, j;
      for (;;) {
        std::string k;
        if (c == '{') {
          need(peek(s, p) == '"', "json: key expected");
          k = text(s, p);
          need(peek(s, p) == ':', "json: ':' expected");
          ++p;
        }
        Json v = value(s, p, depth + 1);
        if (c == '{') j.obj[k] = std::move(v);
        else j.arr.push_back(std::move(v));
        char e = peek(s, p);
        ++p;
        if (e == end) return j;
        need(e == ',', "json: ',' expected");
      }
    }
    if (c == '"') return j.kind = Str, j.str = text(s, p), j;
    for (auto [w, k, n] : {std::tuple{"true", Bool, 1.0}, {"false", Bool, 0.0}, {"null", Null, 0.0}})
      if (!s.compare(p, strlen(w), w)) return p += strlen(w), j.kind = k, j.num = n, j;
    char *end;
    j.num = strtod(s.c_str() + p, &end);
    need(end != s.c_str() + p, "json: value expected");
    p = end - s.c_str();
    return j.kind = Num, j;
  }
};

std::string read_file(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  need(bool(f), path + ": cannot open");
  return {std::istreambuf_iterator<char>(f), {}};
}

// A C-order .npy file, mapped.
struct Npy {
  std::vector<int64_t> shape;
  std::string descr;
  const void *data = nullptr;
  size_t count = 1;

  Npy(const Npy &) = delete;
  ~Npy() { munmap(map_, size_); }
  explicit Npy(const std::string &path, const char *want) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    need(fd >= 0, path + ": cannot open");
    struct stat st;
    fstat(fd, &st);
    size_t size = st.st_size;
    const char *m = size > 12 ? (const char *)mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0) : nullptr;
    close(fd);
    map_ = (void *)m, size_ = size;
    need(m && m != MAP_FAILED && !memcmp(m, "\x93NUMPY", 6), path + ": not a .npy file");
    bool v1 = m[6] == 1;
    size_t at = v1 ? 10 : 12, len = (uint8_t)m[8] | (uint8_t)m[9] << 8;
    if (!v1) len |= (size_t)(uint8_t)m[10] << 16 | (size_t)(uint8_t)m[11] << 24;
    need(at + len <= size, path + ": cut short");
    std::string h(m + at, len);
    auto after = [&](const std::string &k) {
      size_t p = h.find("'" + k + "':");
      need(p != std::string::npos, path + ": no " + k);
      return h.substr(p + k.size() + 3);
    };
    std::string d = after("descr"), s = after("shape");
    descr = d.substr(d.find('\'') + 1, 3);
    need(descr == want, path + ": " + descr + ", not " + want);
    need(after("fortran_order").find("False") < 3, path + ": Fortran order");
    std::istringstream in(s.substr(s.find('(') + 1, s.find(')') - s.find('(') - 1));
    for (std::string t; std::getline(in, t, ',');)
      if (t.find_first_of("0123456789") != std::string::npos) shape.push_back(std::stoll(t)), count *= shape.back();
    need(at + len + count * (want[1] == 'f' ? 4 : 1) <= size, path + ": cut short");
    data = m + at + len;
  }

 private:
  void *map_ = nullptr;
  size_t size_ = 0;
};

std::vector<float> floats(const std::string &path, size_t n) {
  Npy a(path, "<f4");
  need(a.count == n, path + ": " + std::to_string(a.count) + " values, not " + std::to_string(n));
  const float *p = (const float *)a.data;
  return {p, p + n};
}

// ---- the card

struct Buf {  // a dmabuf, mapped, with a device file attached to it (card_dma.cpp)
  int fd = -1, dev = -1;
  size_t size = 0;
  void *p = nullptr;
};

class Card {
 public:
  int rows, cores, groups, layers, gb;
  std::map<std::string, std::pair<int, int>> shapes;  // matrix -> K, N

  explicit Card(const std::string &axm) {
    Json m = Json::parse(read_file(axm + ".json"));
    need(m.truthy("fused") && m.has("host_io") && m.has("head_gmax"), axm + ": not a fused_build.py --host-io model");
    rows = m["rows"].i(), cores = m["cores"].i(), groups = m["groups"].i(), layers = m["layers"].i();
    gb = m["head_gmax"].i();
    for (auto &[k, v] : m["shapes"].obj) shapes[k] = {(int)v.arr.at(0).i(), (int)v.arr.at(1).i()};
    for (auto &[k, v] : m["host_io"].obj) at_[k] = v.i();
    ctx_ = axr_create_context();
    need(ctx_, "axr_create_context");
    axrDeviceInfo *devs = nullptr;
    size_t n = axr_list_devices(ctx_, &devs);
    need(n == 1, "one card expected, found " + std::to_string(n));  // /dev/metis-* must be this one
    axrConnection *conn = axr_device_connect(ctx_, &devs[0], cores, nullptr);
    need(conn, "connect: " + error());
    axrModel *model = axr_load_model(ctx_, axm.c_str());
    need(model, "load: " + error());
    std::string c = std::to_string(cores);
    axrProperties *p = axr_create_properties(
        ctx_, ("num_sub_devices=" + c + "\naipu_cores=" + c + "\ninput_dmabuf=1\noutput_dmabuf=1").c_str());
    inst_ = axr_load_model_instance(conn, model, p);
    need(inst_, "instance: " + error());
    char dev[256];
    int found = cd_device(dev, sizeof dev);
    need(found == 1, "one /dev/metis-* expected, found " + std::to_string(found));
    dev_ = dev;
    find_pool();
  }
  ~Card() { axr_destroy(AXR_OBJECT(ctx_)); }

  Buf alloc(size_t size) {
    Buf b;
    b.fd = cd_alloc(size), b.size = size;
    need(b.fd >= 0, "dmabuf: " + std::string(strerror(-b.fd)));
    b.p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, b.fd, 0);
    need(b.p != MAP_FAILED, "dmabuf: mmap");
    b.dev = cd_open(dev_.c_str(), b.fd);
    need(b.dev >= 0, "dmabuf: attach: " + std::string(strerror(-b.dev)));
    return b;
  }
  // A whole buffer to (write) or from the pool's buffer `name`, beside whatever the card computes.
  void move(const Buf &b, const std::string &name, bool write) {
    int r = cd_xfer(b.dev, pool_ + at_.at(name), b.size, write);
    need(!r, name + ": transfer: " + strerror(-r));
  }
  // No lock: the groups' graphs touch disjoint buffers, and the runtime runs one graph at a time.
  void run(const std::string &graph, const Buf *in = nullptr) {
    axrArgument a{};
    if (in) a.fd = in->fd, a.size = in->size;
    axrResult r = axr_run_graph_model_instance(inst_, graph.c_str(), &a, in ? 1 : 0, nullptr, 0);
    need(r == AXR_SUCCESS, graph + ": " + axr_error_string(r) + ": " + error());
  }

 private:
  axrContext *ctx_ = nullptr;
  axrModelInstance *inst_ = nullptr;
  std::map<std::string, uint64_t> at_;  // the pool's buffers (fused_build.layout)
  uint64_t pool_ = 0;
  std::string dev_;

  std::string error() {
    const char *s = axr_last_error_string(AXR_OBJECT(ctx_));
    return s ? s : "";
  }
  // The runtime does not tell where it put the model's pool: note where its upload of each group's h goes, and check that by
  // reading random rows back from there before anything is written to the card.
  void find_pool() {
    size_t size = at_.at("rows");
    Buf h = alloc(size), back = alloc(size);
    bool have = false;
    for (int g = 0; g < groups; ++g) {
      std::mt19937_64 r(g);
      for (size_t i = 0; i < size / 2; ++i) ((uint16_t *)h.p)[i] = (r() & 0x83ff) | 0x3c00;  // finite fp16: +-1 .. 2
      std::string n = std::to_string(g), b = "B" + n;
      need(cd_watch(size), "card_dma: libaxldev's ioctl not found");
      run("start_g" + n, &h);
      uint64_t at = cd_watched();
      need(at, "card_dma: the runtime's upload was not seen");
      need(!have || at - at_.at(b) == pool_, "card_dma: the groups' buffers are not in one pool");
      pool_ = at - at_.at(b), have = true;
      memset(back.p, 0, size);
      move(back, b, false);
      need(!memcmp(back.p, h.p, size), "card_dma: the pool is not where the runtime's upload went");
    }
    for (Buf *b : {&h, &back}) munmap(b->p, b->size), close(b->dev), close(b->fd);
  }
};

// ---- the model

struct Seg {  // one sequence's rows of a pass: n tokens at positions pos ..
  int slot, pos, n;
  const int32_t *ids;
  bool pick;  // the next token after them is wanted
};

class Model {
 public:
  int H, nh, nkv, hd, ctx, slots, vocab;
  Card card;

  Model(const std::string &dir, const std::string &axm, int slots_, int ctx_)
      : ctx(ctx_), slots(slots_), card(axm) {
    Json c = Json::parse(read_file(dir + "/config.json"));
    H = c["hidden_size"].i(), nh = c["num_attention_heads"].i(), nkv = c["num_key_value_heads"].i();
    hd = c["head_dim"].i(), vocab = c["vocab_size"].i();
    int L = c["num_hidden_layers"].i(), pattern = c["sliding_window_pattern"].i(), nq = card.shapes.at("qkv").second;
    need(L == card.layers, "the .axm has " + std::to_string(card.layers) + " of " + std::to_string(L) + " layers");
    need(card.shapes.at("o") == std::pair(nh * hd, H) && nq == (nh + 2 * nkv) * hd, "the .axm is another model's");
    need(ctx <= (c.has("window_size") ? c["window_size"].i() : ctx), "--ctx over the sliding window");
    vocab = std::min(vocab, card.shapes.at("head").second);
    embed_ = std::make_unique<Npy>(dir + "/embed.npy", "<f4");
    need(embed_->shape == std::vector<int64_t>{embed_->shape.at(0), H} && embed_->shape[0] >= vocab, "embed.npy: shape");
    norm_ = floats(dir + "/norm.npy", H);
    head_s_ = floats(dir + "/head.s.npy", card.shapes.at("head").second);
    head_t(dir);
    rope(c);
    for (int i = 0; i < L; ++i) {
      std::string p = dir + "/l" + std::to_string(i) + ".";
      Layer l{floats(p + "qkv.s.npy", nq), floats(p + "n_q.npy", hd), floats(p + "n_k.npy", hd), (i + 1) % pattern == 0,
              nullptr, nullptr};
      for (float &s : l.scale) s /= OUT_SCALE;
      size_t bytes = kv_row() * ctx * slots;  // zero pages: a slot's memory is what its positions touch
      for (uint16_t **k : {&l.K, &l.V}) {
        *k = (uint16_t *)mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        need(*k != MAP_FAILED, "no memory for the KV cache");
      }
      layers_.push_back(std::move(l));
    }
    int C = card.cores, R = card.rows;
    for (int g = 0; g < card.groups; ++g)
      group_.push_back({card.alloc((size_t)R * H * 2), card.alloc((size_t)2 * R * nh * hd), card.alloc((size_t)R * nq * 2),
                        card.alloc((size_t)C * R * gmax_groups() * BLOCK * 2)});
  }

  // One pass of group g over at most card.rows rows. next[s]: segment s's next token (-1 unless `pick`).
  void step(int g, const std::vector<Seg> &segs, std::vector<int32_t> &next) {
    Group &b = group_.at(g);
    const int R = card.rows, L = card.layers;
    std::vector<int32_t> slot, pos;
    uint16_t *h = (uint16_t *)b.h.p;
    for (const Seg &s : segs)
      for (int k = 0; k < s.n; ++k) {
        need((int)slot.size() < R, "a pass over the card's rows");
        to_half((const float *)embed_->data + (size_t)s.ids[k] * H, h + slot.size() * H, H);
        slot.push_back(s.slot), pos.push_back(s.pos + k);
      }
    const int n = slot.size();
    memset(h + (size_t)n * H, 0, (size_t)(R - n) * H * 2);
    std::string gs = std::to_string(g);
    card.run("start_g" + gs, &b.h);
    card.move(b.qkv, "out" + gs, false);
    for (int i = 0; i < L; ++i) {
      const Layer &l = layers_[i];
      AttArgs a{(const uint16_t *)b.qkv.p, l.scale.data(), l.nq.data(), l.nk.data(), cos_[l.full].data(), sin_[l.full].data(),
                l.K, l.V, slot.data(), pos.data(), (int8_t *)b.att.p, n, R, card.cores, nh, nkv, hd, ctx, SPLIT_LO};
      hk_attention(&a);
      card.move(b.att, "att" + gs, true);
      card.run("l" + std::to_string(i) + "_g" + gs);
      card.move(i + 1 < L ? b.qkv : b.gmax, "out" + gs, false);
    }
    card.move(b.h, "B" + gs, false);
    pick(b, segs, next);
  }

  // The first n positions of a slot's cache, to or from a buffer of prefix_bytes(n).
  size_t prefix_bytes(int n) const { return 2 * layers_.size() * kv_row() * n; }
  void prefix(int slot, int n, char *buf, bool save) {
    size_t part = (size_t)n * hd * 2;
    for (Layer &l : layers_)
      for (uint16_t *k : {l.K, l.V})
        for (int j = 0; j < nkv; ++j, buf += part) {
          char *at = (char *)(k + ((size_t)slot * nkv + j) * ctx * hd);
          save ? memcpy(buf, at, part) : memcpy(at, buf, part);
        }
  }

 private:
  struct Layer {
    std::vector<float> scale, nq, nk;
    bool full;  // full attention's RoPE (else the sliding window's)
    uint16_t *K, *V;  // [slots, nkv, ctx, hd] fp16
  };
  struct Group {
    Buf h, att, qkv, gmax;
  };
  std::unique_ptr<Npy> embed_, head_;
  std::vector<float> norm_, head_s_, cos_[2], sin_[2];  // [ctx, hd]
  std::vector<Layer> layers_;
  std::vector<Group> group_;

  size_t kv_row() const { return (size_t)nkv * hd * 2; }
  int head_cols() const { return card.shapes.at("head").second / card.cores; }
  int gmax_groups() const { return head_cols() / BLOCK / card.gb; }
  static void to_half(const float *s, uint16_t *d, int n) {
    for (int i = 0; i < n; i += 8) _mm_storeu_si128((__m128i *)(d + i), _mm256_cvtps_ph(_mm256_loadu_ps(s + i), 0));
  }

  void head_t(const std::string &dir) {
    std::string path = dir + "/head.qT.npy";
    int K = card.shapes.at("head").first, N = card.shapes.at("head").second;
    if (access(path.c_str(), R_OK)) {
      Npy q(dir + "/head.q.npy", "|i1");
      need(q.shape == std::vector<int64_t>{K, N}, "head.q.npy: shape");
      std::vector<int8_t> t((size_t)K * N);
      const int8_t *s = (const int8_t *)q.data;
      for (int k0 = 0; k0 < K; k0 += 64)
        for (int j = 0; j < N; ++j)
          for (int k = k0; k < std::min(K, k0 + 64); ++k) t[(size_t)j * K + k] = s[(size_t)k * N + j];
      std::string h = "{'descr': '|i1', 'fortran_order': False, 'shape': (" + std::to_string(N) + ", " + std::to_string(K) +
                      "), }";
      h.resize(128 - 10 - 1, ' ');
      h += '\n';
      std::string tmp = path + ".tmp" + std::to_string(getpid());
      std::ofstream f(tmp, std::ios::binary);
      f.write("\x93NUMPY\x01\x00\x76\x00", 10);
      f << h;
      f.write((const char *)t.data(), t.size());
      f.close();
      need(f && !rename(tmp.c_str(), path.c_str()), path + ": cannot write");
    }
    head_ = std::make_unique<Npy>(path, "|i1");
    need(head_->shape == std::vector<int64_t>{N, K}, path + ": shape");
  }

  // plamo3_reference.py: the sliding layers' RoPE and the full ones' YaRN.
  void rope(const Json &c) {
    double local = c["rope_local_theta"].d(), base = c["rope_theta"].d(), factor = c["rope_scaling_factor"].d();
    const Json &y = c["rope_parameters"]["full_attention"];
    need(y["rope_type"].str == "yarn", "config: full attention without YaRN");
    double orig = y["original_max_position_embeddings"].d();
    const int dh = hd / 2;
    double low = dh * std::log(orig / (y["beta_fast"].d() * 2 * M_PI)) / std::log(base);
    double high = dh * std::log(orig / (y["beta_slow"].d() * 2 * M_PI)) / std::log(base);
    for (int full = 0; full < 2; ++full) {
      double conc = full ? 0.1 * std::log(factor) + 1.0 : 1.0;
      cos_[full].resize((size_t)ctx * hd), sin_[full].resize((size_t)ctx * hd);
      for (int k = 0; k < dh; ++k) {
        double freq = std::pow(full ? base : local, 2.0 * k / hd), inv = 1.0 / freq;
        if (full) {
          double mask = 1 - std::clamp((k - low) / (high - low), 0.0, 1.0);
          inv = 1.0 / (factor * freq) * (1 - mask) + inv * mask;
        }
        for (int p = 0; p < ctx; ++p)
          for (int j : {k, k + dh}) {
            cos_[full][(size_t)p * hd + j] = (float)(std::cos(p * inv) * conc);
            sin_[full][(size_t)p * hd + j] = (float)(std::sin(p * inv) * conc);
          }
      }
    }
  }

  // The next tokens from the card's gmax, each lane's largest logit over groups of gb column blocks, and its final h: the
  // host recomputes the columns of a row's best entries (up to 4, those within 0.4%: the card rounds through fp16).
  void pick(Group &b, const std::vector<Seg> &segs, std::vector<int32_t> &next) {
    const int C = card.cores, R = card.rows, G = gmax_groups(), GB = card.gb, Nc = head_cols(), lane = G * BLOCK;
    constexpr int MOST = 4;
    constexpr float TOL = 4e-3f;
    std::vector<int> want;
    std::vector<float> x, v(BLOCK);
    std::vector<int64_t> cols, at{0};
    next.assign(segs.size(), -1);
    int end = 0;
    for (size_t s = 0; s < segs.size(); ++s) {
      end += segs[s].n;
      if (!segs[s].pick) continue;
      const int r = end - 1;
      want.push_back(s);
      size_t x0 = x.size();
      x.resize(x0 + H);
      float sum = 0;
      const uint16_t *h = (const uint16_t *)b.h.p + (size_t)r * H;
      __m256 acc = _mm256_setzero_ps();
      for (int i = 0; i < H; i += 8) {
        __m256 y = _mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)(h + i)));
        _mm256_storeu_ps(&x[x0 + i], y);
        acc = _mm256_fmadd_ps(y, y, acc);
      }
      float a8[8];
      _mm256_storeu_ps(a8, acc);
      for (float a : a8) sum += a;
      const float k = 1.0f / std::sqrt(sum / H + EPS);
      for (int i = 0; i < H; ++i) x[x0 + i] = x[x0 + i] * k * norm_[i];
      std::pair<float, int> top[MOST];
      std::fill(top, top + MOST, std::pair(-INFINITY, -1));
      for (int c = 0; c < C; ++c)
        for (int e = 0; e < lane; e += 8) {
          const uint16_t *g = (const uint16_t *)b.gmax.p + ((size_t)c * R + r) * lane + e;
          __m256 y = _mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)g));
          if (!_mm256_movemask_ps(_mm256_cmp_ps(y, _mm256_set1_ps(top[MOST - 1].first), _CMP_GT_OQ))) continue;
          _mm256_storeu_ps(v.data(), y);
          for (int j = 0; j < 8; ++j)
            if (v[j] > top[MOST - 1].first) {
              int t = MOST - 1;
              for (; t && v[j] > top[t - 1].first; --t) top[t] = top[t - 1];
              top[t] = {v[j], c * lane + e + j};
            }
        }
      need(top[0].second >= 0, "the head returned no number");
      for (auto [t, e] : top)
        if (e >= 0 && t >= top[0].first - TOL * std::fabs(top[0].first))
          for (int k2 = 0; k2 < GB; ++k2)
            cols.push_back((int64_t)(e / lane) * Nc + (int64_t)(e / BLOCK % G) * GB * BLOCK + e % BLOCK + k2 * BLOCK);
      at.push_back(cols.size());
    }
    if (want.empty()) return;
    std::vector<int64_t> ids(want.size());
    hk_rescore((const int8_t *)head_->data, head_s_.data(), x.data(), want.size(), H, cols.data(), at.data(), ids.data());
    for (size_t j = 0; j < want.size(); ++j) next[want[j]] = ids[j];
  }
};

// ---- serving

struct Batch {  // the prompts of one request
  std::vector<std::vector<int32_t>> prompts, outs;
  std::vector<int> max_new;
  std::vector<int> waiting;  // the longest last: taken from the end, so that a queue's last sequences are short ones
  int left = 0;              // sequences not finished
  int shared = 0;            // the tokens all prompts start with (a chat template): run once
  enum { None, Running, Ready } prefix = None;
  std::vector<char> kv;  // their cache
};

class Server {
 public:
  std::atomic<int64_t> passes{0}, rows{0};

  Server(Model &m) : m_(m), n_(m.card.groups), inbox_(m.card.groups) {
    for (int s = m.slots; s--;) free_.push_back(s);
    for (int g = 0; g < m.card.groups; ++g) threads_.emplace_back([this, g] {
        try {
          serve(g);
        } catch (const std::exception &e) {  // the card's or the cache's state is unknown now: no answer is better than a wrong one
          std::cerr << "plamo3_serve: " << e.what() << std::endl;
          _exit(1);
        }
      });
  }
  ~Server() {
    {
      std::lock_guard<std::mutex> l(mu_);
      stop_ = true;
    }
    cv_.notify_all();
    for (auto &t : threads_) t.join();
  }

  // Greedy continuations, each up to a stop token (kept), its limit or the cache's end. Throws on a request it cannot take.
  std::vector<std::vector<int32_t>> generate(std::vector<std::vector<int32_t>> prompts, std::vector<int> max_new) {
    need(prompts.size() == max_new.size(), "a limit for every prompt expected");
    for (size_t i = 0; i < prompts.size(); ++i) {
      need(!prompts[i].empty() && (int)prompts[i].size() < m_.ctx, "a prompt of " + std::to_string(prompts[i].size()) +
           " tokens: 1 .. " + std::to_string(m_.ctx - 1) + " fit");
      need(max_new[i] > 0, "a limit under 1");
      for (int t : prompts[i]) need(t >= 0 && t < m_.vocab, "token " + std::to_string(t) + " is not in the vocabulary");
    }
    if (prompts.empty()) return {};
    auto b = std::make_shared<Batch>();
    b->prompts = std::move(prompts), b->max_new = std::move(max_new);
    b->left = b->prompts.size();
    b->outs.resize(b->left);
    if (b->left > m_.card.groups) {
      const auto &p = b->prompts;
      int n = p[0].size() - 1;
      for (const auto &q : p) {
        n = std::min<int>(n, q.size() - 1);
        n = std::mismatch(p[0].begin(), p[0].begin() + n, q.begin()).first - p[0].begin();
      }
      b->shared = n;
    }
    for (int i = 0; i < b->left; ++i) b->waiting.push_back(i);
    std::stable_sort(b->waiting.begin(), b->waiting.end(),
                     [&](int x, int y) { return b->prompts[x].size() < b->prompts[y].size(); });
    std::unique_lock<std::mutex> l(mu_);
    queue_.push_back(b);
    cv_.notify_all();
    cv_.wait(l, [&] { return !b->left; });
    return std::move(b->outs);
  }

 private:
  struct Seq {
    std::shared_ptr<Batch> b;
    int i, slot;
    int fed = 0;      // tokens in the cache
    int left = 0;     // prompt tokens not fed
    bool leader = false;  // it runs its batch's shared tokens
    bool copy = false;    // the shared tokens' cache is to be copied into its slot
  };
  Model &m_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<std::shared_ptr<Batch>> queue_;  // requests with waiting prompts, in order of arrival
  std::vector<int> free_;
  std::vector<int> n_;  // each group's sequences, 0: idle
  std::vector<std::vector<Seq>> inbox_;
  bool stop_ = false;
  std::vector<std::thread> threads_;

  // The next prompt that can start (mu_ held).
  bool take(Seq &s) {
    if (free_.empty()) return false;
    for (auto it = queue_.begin(); it != queue_.end(); ++it) {
      Batch &b = **it;
      if (b.shared && b.prefix == Batch::Running) continue;
      s = Seq{*it, b.waiting.back(), free_.back()};
      b.waiting.pop_back(), free_.pop_back();
      s.left = b.prompts[s.i].size();
      if (b.shared && b.prefix == Batch::None) s.leader = true, b.prefix = Batch::Running;
      else if (b.shared) s.copy = true, s.fed = b.shared, s.left -= b.shared;
      if (b.waiting.empty()) queue_.erase(it);
      return true;
    }
    return false;
  }

  void serve(int me) {
    const int R = m_.card.rows, most = std::min(R, std::max(1, m_.slots / m_.card.groups));
    std::vector<Seq> live;
    std::vector<Seg> segs;
    std::vector<int> of;  // a segment's sequence
    std::vector<int32_t> next;
    for (;;) {
      segs.clear(), of.clear();
      {
        std::unique_lock<std::mutex> l(mu_);
        for (;;) {
          for (Seq &s : inbox_[me]) live.push_back(std::move(s));
          inbox_[me].clear();
          // nothing waits and two groups fit one pass: one takes the other's sequences (a pass costs the card nearly the
          // same whatever its rows; the groups share the cache, so only the bookkeeping moves)
          if (queue_.empty() && !live.empty())
            for (int g = 0; g < (int)n_.size(); ++g)
              if (g != me && n_[g] && n_[g] + (int)live.size() <= R) {
                n_[g] += live.size();
                for (Seq &s : live) inbox_[g].push_back(std::move(s));
                live.clear();
                break;
              }
          int room = R;
          for (Seq &s : live) room -= !s.left;
          for (Seq &s : live) room -= std::min(room, s.left);
          for (Seq s; room > 0 && (int)live.size() < most && take(s);) {
            room -= std::min(room, s.left);
            live.push_back(std::move(s));
          }
          n_[me] = live.size();
          if (!live.empty()) break;
          if (stop_) return;
          cv_.wait(l);
        }
      }
      for (Seq &s : live)
        if (s.copy) m_.prefix(s.slot, s.b->shared, s.b->kv.data(), false), s.copy = false;
      int room = R;
      for (size_t j = 0; j < live.size(); ++j)
        if (!live[j].left) segs.push_back({live[j].slot, live[j].fed, 1, &live[j].b->outs[live[j].i].back(), true}),
                           of.push_back(j), --room;
      for (size_t j = 0; j < live.size() && room > 0; ++j)
        if (Seq &s = live[j]; s.left) {
          int n = std::min(room, s.left);
          segs.push_back({s.slot, s.fed, n, s.b->prompts[s.i].data() + s.fed, n == s.left});
          of.push_back(j), room -= n;
        }
      m_.step(me, segs, next);
      ++passes, rows += R - room;
      std::vector<Seq *> done;
      bool wake = false;
      for (size_t k = 0; k < segs.size(); ++k) {
        Seq &s = live[of[k]];
        s.fed += segs[k].n;
        if (s.left) s.left -= segs[k].n;
        if (s.leader && s.fed >= s.b->shared) {
          s.leader = false;
          s.b->kv.resize(m_.prefix_bytes(s.b->shared));
          m_.prefix(s.slot, s.b->shared, s.b->kv.data(), true);
          std::lock_guard<std::mutex> l(mu_);
          s.b->prefix = Batch::Ready;
          wake = true;
        }
        if (!segs[k].pick) continue;
        std::vector<int32_t> &o = s.b->outs[s.i];
        o.push_back(next[k]);
        if (stop_token(next[k]) || (int)o.size() >= s.b->max_new[s.i] || s.fed + 1 >= m_.ctx) done.push_back(&s);
      }
      if (!done.empty()) {
        std::lock_guard<std::mutex> l(mu_);
        for (Seq *s : done) {
          free_.push_back(s->slot);
          --s->b->left;
          s->slot = -1;
        }
        wake = true;
      }
      if (wake) cv_.notify_all();
      live.erase(std::remove_if(live.begin(), live.end(), [](const Seq &s) { return s.slot < 0; }), live.end());
    }
  }
};

// ---- the commands

struct Eval {  // {"ids": [..], "ref": [..]} a line: a prompt and what is expected of it, whose length is the limit
  std::vector<std::vector<int32_t>> ids, ref;
  std::vector<int32_t> most;
  explicit Eval(const std::string &path) {
    std::ifstream f(path);
    need(bool(f), path + ": cannot open");
    for (std::string line; std::getline(f, line);) {
      if (line.empty()) continue;
      Json j = Json::parse(line);
      ids.push_back(j["ids"].ints()), ref.push_back(j["ref"].ints());
      most.push_back(ref.back().size());
    }
  }
  void report(const std::vector<std::vector<int32_t>> &outs, double dt, const std::string &dump) const {
    size_t same = 0, agree = 0, total = 0, made = 0;
    for (size_t i = 0; i < outs.size(); ++i) {
      const auto &o = outs[i], &r = ref[i];
      size_t k = 0;
      while (k < o.size() && k < r.size() && o[k] == r[k]) ++k;
      same += o == r, agree += k, total += r.size(), made += o.size();
    }
    printf("%zu rows: %zu identical, %zu/%zu tokens before the first difference; %zu tokens in %.1fs (%.1f tok/s)\n",
           outs.size(), same, agree, total, made, dt, made / dt);
    if (dump.empty()) return;
    std::ofstream d(dump);
    d << "[";
    for (size_t i = 0; i < outs.size(); ++i) {
      d << (i ? ", [" : "[");
      for (size_t k = 0; k < outs[i].size(); ++k) d << (k ? ", " : "") << outs[i][k];
      d << "]";
    }
    d << "]\n";
    need(bool(d.flush()), dump + ": cannot write");
  }
};

int run(Model &m, const Eval &e, const std::string &dump) {
  Server s(m);
  auto t = Clock::now();
  auto outs = s.generate(e.ids, e.most);
  e.report(outs, since(t), dump);
  printf("%ld passes, %.1f of %d rows used a pass\n", (long)s.passes, (double)s.rows / std::max<int64_t>(1, s.passes),
         m.card.rows);
  return 0;
}

constexpr uint8_t INT32 = 6;  // ONNX TensorProto.DataType
std::vector<int32_t> int32s(const onnx_remote::Tensor &t, const char *what) {
  need(t.dtype == INT32 && t.raw_data.size() % 4 == 0, std::string(what) + ": an INT32 tensor expected");
  std::vector<int32_t> v(t.raw_data.size() / 4);
  if (!v.empty()) memcpy(v.data(), t.raw_data.data(), t.raw_data.size());
  return v;
}
onnx_remote::Tensor tensor(const std::vector<int32_t> &v) {
  onnx_remote::Tensor t;
  t.shape = {(int64_t)v.size()};
  t.dtype = INT32;
  t.raw_data.assign((const uint8_t *)v.data(), (const uint8_t *)(v.data() + v.size()));
  return t;
}

// generate(ids, lens, max_new) -> (ids, lens): the prompts' tokens one after another and each one's count and limit.
void generate(Server &s, const onnx_remote::Request &q, onnx_remote::Response &r) {
  need(q.inputs.size() == 3, "generate: three inputs expected (ids, lens, max_new)");
  std::vector<int32_t> ids = int32s(q.inputs[0], "ids"), lens = int32s(q.inputs[1], "lens"),
                       most = int32s(q.inputs[2], "max_new"), out, out_lens;
  std::vector<std::vector<int32_t>> prompts;
  size_t at = 0;
  for (int32_t n : lens) {
    need(n > 0 && at + n <= ids.size(), "generate: lens and ids do not fit");
    prompts.emplace_back(ids.begin() + at, ids.begin() + at + n);
    at += n;
  }
  need(at == ids.size(), "generate: lens and ids do not fit");
  auto t = Clock::now();
  for (const auto &o : s.generate(std::move(prompts), most)) {
    out.insert(out.end(), o.begin(), o.end());
    out_lens.push_back(o.size());
  }
  if (q.profiling != onnx_remote::ProfilingLevel::Off)
    r.profile.push_back({"generate", "device", 0, (uint64_t)(1e6 * since(t)), std::to_string(out.size()) + " tokens"});
  r.outputs = {tensor(out), tensor(out_lens)};
  r.ok = true;
}

std::atomic<bool> g_stop{false};

int serve(Model &m, uint16_t port) {
  struct sigaction sa {};  // no SA_RESTART: a blocked accept() returns
  sa.sa_handler = [](int) { g_stop = true; };
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGTERM, &sa, nullptr);
  signal(SIGPIPE, SIG_IGN);
  Server s(m);
  int listener = onnx_remote::listen_tcp(port);
  need(listener >= 0, "port " + std::to_string(port) + ": " + strerror(errno));
  std::string manifest =
      "{\"schema_version\":1,\"protocol\":\"" ONNX_REMOTE_PROTOCOL "\",\"protocol_version\":" ONNX_REMOTE_PROTOCOL_VERSION_STR
      ",\"runner_id\":\"metis-plamo3\",\"ready\":true,\"graph_execution\":false,\"supported_ops\":[\"generate\"],"
      "\"supported_dtypes\":[\"INT32\"],\"profiling\":true,\"ctx\":" + std::to_string(m.ctx) + ",\"slots\":" +
      std::to_string(m.slots) + ",\"rows\":" + std::to_string(m.card.rows) + "}";
  constexpr int MOST_CLIENTS = 256;
  std::atomic<int> clients{0};
  std::cerr << "plamo3_serve listening on " << port << std::endl;
  while (!g_stop) {
    int fd = onnx_remote::accept_tcp(listener);
    if (fd < 0) continue;
    onnx_remote::set_socket_io_timeout(fd, 30000);  // a client's silence, not the time its request takes here
    ++clients;
    std::thread([&, fd] {  // a thread a client: their requests share the passes
      onnx_remote::Request q;
      onnx_remote::Response r;
      std::string error;
      if (clients > MOST_CLIENTS) r.error = "too many clients";
      else if (!onnx_remote::receive_request(fd, q, error)) r.error = error;
      else {
        r.request_id = q.request_id;
        try {
          if (q.op == "capabilities") r.ok = true, r.artifact_id = "metis-plamo3", r.manifest = manifest;
          else if (q.op == "generate") generate(s, q, r);
          else r.error = "unsupported op: " + q.op;
        } catch (const std::exception &e) {
          r.ok = false, r.error = e.what();
        }
      }
      if (!onnx_remote::send_response(fd, r, error)) std::cerr << "response: " << error << std::endl;
      onnx_remote::close_socket(fd);
      --clients;
    }).detach();
  }
  onnx_remote::close_socket(listener);
  while (clients) usleep(10000);  // the requests taken are answered
  return 0;
}

int ask(const std::string &where, const Eval &e, int clients, const std::string &dump) {
  size_t colon = where.rfind(':');
  need(colon != std::string::npos, "HOST:PORT expected");
  const int n = e.ids.size(), port = std::stoi(where.substr(colon + 1));
  std::vector<std::vector<int32_t>> outs(n);
  std::vector<std::string> errors(clients);
  std::vector<std::thread> threads;
  auto t = Clock::now();
  for (int c = 0; c < clients; ++c)
    threads.emplace_back([&, c] {
      std::vector<int32_t> ids, lens, most;
      for (int i = c; i < n; i += clients)
        ids.insert(ids.end(), e.ids[i].begin(), e.ids[i].end()), lens.push_back(e.ids[i].size()), most.push_back(e.most[i]);
      onnx_remote::Request q;
      onnx_remote::Response r;
      q.request_id = c + 1, q.op = "generate", q.inputs = {tensor(ids), tensor(lens), tensor(most)};
      int fd = onnx_remote::connect_tcp(where.substr(0, colon), port);
      if (fd < 0) return void(errors[c] = "cannot connect to " + where);
      try {
        need(onnx_remote::send_request(fd, q, errors[c]) && onnx_remote::receive_response(fd, r, errors[c]), errors[c]);
        need(r.ok, r.error);
        need(r.request_id == q.request_id && r.outputs.size() == 2, "not an answer to the request");
        std::vector<int32_t> out = int32s(r.outputs[0], "ids"), at = int32s(r.outputs[1], "lens");
        need(at.size() == lens.size(), "not an answer to the request");
        size_t p = 0;
        for (size_t k = 0; k < at.size(); p += at[k++]) {
          need(at[k] > 0 && p + at[k] <= out.size(), "not an answer to the request");
          outs[c + k * clients].assign(out.begin() + p, out.begin() + p + at[k]);
        }
      } catch (const std::exception &x) {
        errors[c] = x.what();
      }
      onnx_remote::close_socket(fd);
    });
  for (auto &x : threads) x.join();
  for (const std::string &x : errors) need(x.empty(), x);
  e.report(outs, since(t), dump);
  return 0;
}

int usage() {
  std::cerr << "usage: plamo3_serve run PACKED MODEL.axm EVAL.jsonl [--dump OUT.json]\n"
               "       plamo3_serve serve PACKED MODEL.axm [--port 39506]\n"
               "       both: [--slots 576] [--workers 3] [--ctx 256]\n"
               "       plamo3_serve ask HOST:PORT EVAL.jsonl [--clients 1] [--dump OUT.json]\n";
  return 2;
}

}  // namespace

int main(int argc, char **argv) {
  std::vector<std::string> pos;
  std::map<std::string, std::string> opt{{"--slots", "576"}, {"--workers", "3"}, {"--ctx", "256"}, {"--port", "39506"},
                                         {"--dump", ""}, {"--clients", "1"}};
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a.compare(0, 2, "--")) pos.push_back(a);
    else if (opt.count(a) && i + 1 < argc) opt[a] = argv[++i];
    else return usage();
  }
  bool eval = pos.size() == 4 && pos[0] == "run";
  bool client = pos.size() == 3 && pos[0] == "ask";
  if (!eval && !client && !(pos.size() == 3 && pos[0] == "serve")) return usage();
  try {
    if (client) {
      int n = std::stoi(opt["--clients"]);
      need(n > 0 && n <= 256, "--clients: 1 .. 256");
      return ask(pos[1], Eval(pos[2]), n, opt["--dump"]);
    }
    int slots = std::stoi(opt["--slots"]), workers = std::stoi(opt["--workers"]), ctx = std::stoi(opt["--ctx"]),
        port = std::stoi(opt["--port"]);
    need(slots > 0 && workers >= 0 && ctx > 1 && port > 0 && port < 65536, "an option out of range");
    hk_threads(workers);
    auto t = Clock::now();
    Model m(pos[1], pos[2], slots, ctx);
    std::cerr << "loaded in " << (int)since(t) << "s" << std::endl;
    return eval ? run(m, Eval(pos[3]), opt["--dump"]) : serve(m, port);
  } catch (const std::exception &e) {
    std::cerr << "plamo3_serve: " << e.what() << std::endl;
    return 1;
  }
}
