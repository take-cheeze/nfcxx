// Convolutions and poolings for the tests of the Core ML and ANE back ends: hir lowers each to a chain of slices, which render_coreml
// must find again as one conv or max_pool (lib/uop/nfcuop_window.hpp), and graphs that look like one and are not.
#pragma once
#include <cmath>
#include <cstring>
#include <functional>
#include <memory>

#include "device_cases.hpp"
#include "nfcuop_hir.hpp"

namespace window_cases {
using namespace nfcuop;
using device_cases::random_array;

struct Window {
  std::string label;
  std::shared_ptr<ut::Session> session;
  std::vector<const UOp*> roots;
  std::map<std::string, Array> feeds, weights;
  int windows = 0;   // conv and max_pool operations of the rendering
  std::map<std::string, Array> all() const {
    std::map<std::string, Array> f = feeds;
    f.insert(weights.begin(), weights.end());
    return f;
  }
};

enum After { Nothing, Bias, Quotient, Residual, Last };   // Last: the channels last

struct Spec {
  const char* op;
  Shape x, w;   // w: [outputs, channels / group, kernel...]; of a pooling the kernel
  Shape strides, pads, dilations;
  int64_t group = 1;
  After after = Nothing;
  int windows = 1;
};

inline Window window(const Spec& c, uint32_t seed) {
  using hir::Attribute;
  Window r;
  r.session = std::make_shared<ut::Session>();
  r.windows = c.windows;
  hir::Graph g;
  const bool conv = !std::strcmp(c.op, "Conv");
  const int x = g.add_input("x", DType::Float32, c.x);
  std::vector<int> in{x};
  std::vector<Attribute> attrs{Attribute::Ints("strides", c.strides), Attribute::Ints("pads", c.pads)};
  if (conv) {
    in.push_back(g.add_input("w", DType::Float32, c.w));
    attrs.push_back(Attribute::Ints("dilations", c.dilations));
    attrs.push_back(Attribute::Int("group", c.group));
    r.weights["w"] = random_array(c.w, seed + 1);
  } else {
    attrs.push_back(Attribute::Ints("kernel_shape", c.w));
    if (!std::strcmp(c.op, "AveragePool")) attrs.push_back(Attribute::Int("count_include_pad", 1));
  }
  if (conv && c.after == Bias) {
    in.push_back(g.add_input("b", DType::Float32, {c.w[0]}));
    r.weights["b"] = random_array({c.w[0]}, seed + 2);
  }
  ut::Tensor y = hir::Lowerer(g, *r.session).get(g.add_node(c.op, in, attrs));
  if (c.after == Quotient) {
    Shape one = y.shape();
    one[1] = 1;
    Array d = random_array(one, seed + 3);
    for (Scalar& v : d.data) v.f = std::fabs(v.f) + 1;
    r.weights["d"] = d;
    y = y / r.session->placeholder("d", one);
  }
  if (c.after == Residual) y = y + r.session->placeholder("x", c.x);
  if (c.after == Last) y = y.transpose({0, 2, 3, 1});
  r.roots = {y.uop()};
  r.feeds["x"] = random_array(c.x, seed);
  for (const auto& b : r.session->buffers()) r.weights[b.first] = b.second;
  r.label = std::string(c.op) + " " + to_string(c.x) + " by " + to_string(c.w) + ", strides " + to_string(c.strides) + ", pads " + to_string(c.pads) + ", dilations " + to_string(c.dilations) +
            ", group " + std::to_string(c.group) + ", then " + std::to_string(c.after);
  return r;
}

inline std::vector<Window> windows() {
  const Shape one{1, 1}, none{0, 0, 0, 0}, same{1, 1, 1, 1};
  const std::vector<Spec> specs{
      {"Conv", {1, 4, 20, 22}, {6, 4, 3, 3}, one, same, one},
      {"Conv", {2, 3, 24, 21}, {8, 3, 7, 7}, {2, 2}, {3, 3, 3, 3}, one, 1, Bias},
      {"Conv", {2, 6, 19, 23}, {6, 1, 3, 3}, one, same, one, 6, Residual},
      {"Conv", {1, 4, 20, 22}, {8, 1, 3, 3}, {2, 1}, {1, 0, 0, 1}, one, 4},
      {"Conv", {3, 8, 20, 22}, {12, 2, 3, 2}, one, {2, 0, 1, 1}, {2, 3}, 4, Last},
      {"Conv", {2, 4, 16, 26}, {10, 2, 2, 4}, {1, 3}, {1, 0, 1, 0}, one, 2, Quotient},   // (wrong without the pad and slice)
      {"Conv", {1, 3, 40, 40}, {8, 3, 5, 5}, {5, 5}, none, one, 1, Quotient},
      {"Conv", {1, 4, 24, 24}, {4, 4, 3, 3}, {3, 3}, none, {2, 2}},                      // (dilations that become zeros)
      {"Conv", {1, 6, 30}, {6, 1, 3}, {1}, {0, 0}, {1}, 6},                              // (one axis)
      {"Conv", {2, 4, 40}, {6, 4, 5}, {2}, {2, 2}, {1}, 1, Bias},
      {"Conv", {1, 3, 48, 48}, {8, 3, 16, 16}, {16, 16}, none, one, 1, Bias, 2},         // (two kernels of 8 columns)
      {"Conv", {1, 3, 42, 42}, {8, 3, 14, 14}, {14, 14}, none, one, 1, Nothing, 0},      // (patches: one matmul)
      {"MaxPool", {2, 5, 20, 22}, {2, 2}, {2, 2}, none, one},
      {"MaxPool", {1, 4, 21, 23}, {3, 3}, {2, 2}, none, one},
      {"MaxPool", {1, 4, 21, 23}, {3, 3}, {2, 2}, same, one},                            // (padded with -inf)
      {"MaxPool", {2, 6, 30}, {4}, {2}, {1, 2}, {1}},
      {"MaxPool", {1, 4, 21, 23}, {3, 3}, {3, 3}, none, one, 1, Nothing, 0},             // (a stride that is refused)
      {"Conv", {2, 12, 24, 40}, {3, 4, 5, 9}, one, {0, 3, 0, 2}, {1, 2}, 3, Quotient, 2},   // (17 columns from the first to the last)
      {"AveragePool", {3, 3, 33}, {5}, {3}, {0, 0}, {1}},
      {"AveragePool", {2, 5, 20, 22}, {2, 2}, {2, 2}, none, one},
      {"AveragePool", {1, 4, 21, 23}, {3, 3}, {1, 1}, same, one},
  };
  std::vector<Window> r;
  for (const Spec& c : specs) r.push_back(window(c, static_cast<uint32_t>(10 * r.size() + 1)));
  // Sums of slices that are no window: another weight at one place, a place read twice, a flipped input, terms of two inputs, the
  // weights not known, and three slices, which are no pooling
  auto add = [&](const char* label, const std::function<ut::Tensor(ut::Session&, Window&)>& make) {
    Window w;
    w.label = label;
    w.session = std::make_shared<ut::Session>();
    w.feeds["x"] = random_array({6, 12}, 5);
    w.roots = {make(*w.session, w).uop()};
    r.push_back(w);
  };
  auto slice = [](const ut::Tensor& t, int64_t axis, int64_t from, int64_t n) { return t.slice(axis, true, from, true, from + n); };
  auto term = [slice](const ut::Tensor& w, const ut::Tensor& x, int64_t k, int64_t from) { return ut::matmul(slice(w, 0, k, 1).reshape({4, 6}), slice(x, 1, from, 9)); };
  add("one matmul term with other weights", [&](ut::Session& s, Window& w) {
    const auto x = s.placeholder("x", {6, 12}), a = s.placeholder("w", {3, 4, 6}), b = s.placeholder("v", {3, 4, 6});
    w.weights = {{"w", random_array({3, 4, 6}, 6)}, {"v", random_array({3, 4, 6}, 7)}};
    return term(a, x, 0, 0) + term(b, x, 1, 1) + term(a, x, 2, 2);
  });
  add("a place read twice", [&](ut::Session& s, Window& w) {
    const auto x = s.placeholder("x", {6, 12}), a = s.placeholder("w", {3, 4, 6});
    w.weights = {{"w", random_array({3, 4, 6}, 6)}};
    w.windows = 1;   // (of the first two terms)
    return term(a, x, 0, 0) + term(a, x, 1, 1) + term(a, x, 2, 1);
  });
  add("a flipped input in one term", [&](ut::Session& s, Window& w) {
    const auto x = s.placeholder("x", {6, 12}), a = s.placeholder("w", {3, 4, 6});
    w.weights = {{"w", random_array({3, 4, 6}, 6)}};
    return term(a, x, 0, 0) + term(a, x.flip({0}), 1, 1) + term(a, x, 2, 2);
  });
  add("two inputs", [&](ut::Session& s, Window& w) {
    const auto x = s.placeholder("x", {6, 12}), y = s.placeholder("y", {6, 12}), a = s.placeholder("w", {3, 4, 6});
    w.weights = {{"w", random_array({3, 4, 6}, 6)}};
    w.feeds["y"] = random_array({6, 12}, 8);
    return term(a, x, 0, 0) + term(a, y, 1, 1) + term(a, x, 2, 2);
  });
  add("weights that are an input", [&](ut::Session& s, Window& w) {
    const auto x = s.placeholder("x", {6, 12}), a = s.placeholder("w", {3, 4, 6});
    w.feeds["w"] = random_array({3, 4, 6}, 6);
    return term(a, x, 0, 0) + term(a, x, 1, 1) + term(a, x, 2, 2);
  });
  add("three slices", [&](ut::Session& s, Window&) {
    const auto x = s.placeholder("x", {6, 12});
    return slice(x, 1, 0, 10) + slice(x, 1, 1, 10) + slice(x, 1, 2, 10);
  });
  // The same terms, right: a kernel with a hole (its third place)
  add("a kernel with a hole", [&](ut::Session& s, Window& w) {
    const auto x = s.placeholder("x", {6, 12}), a = s.placeholder("w", {3, 4, 6});
    w.weights = {{"w", random_array({3, 4, 6}, 6)}};
    w.windows = 1;
    return term(a, x, 2, 0) + term(a, x, 0, 1) + term(a, x, 1, 3);
  });
  return r;
}

}  // namespace window_cases
