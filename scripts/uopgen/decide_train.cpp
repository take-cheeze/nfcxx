// decide_train: the training loops of scripts/uopgen/decide.rb on the UOp infrastructure. The policy network (features -> tanh hidden ->
// action logits, softmax) is a graph of the numpy-like API; its gradients come from onnxsim (np::grad, docs/notes/uop-autodiff.md);
// the graph and its gradients are rendered to C and compiled once (the C backend), and every epoch is one run of that program on the
// whole batch. Adam is applied here. Ruby only writes the batch and reads the weights.
//
//   decide_train                        a server: requests on stdin, one answer each on stdout, until end of input
//
// A request, whitespace separated numbers:
//   MODE F A H N EPOCHS LR CLIP        MODE is bc (cross entropy of the actions taken: BC-MAX) or ppo (clipped surrogate, Algorithm 1)
//   P  p_0 ... p_{P-1}                 the parameters flat: w1[H][F], b1[H], w2[A][H], b2[A] (P = H*F + H + A*H + A)
//   T  m_0 ... m_{P-1}  v_0 ... v_{P-1}   Adam's step count and moments (0 and zeros to start)
//   N rows of  x_0 ... x_{F-1}  action  adv  old      adv: the advantage (ppo; ignored by bc), old: the probability the sampler had
// The answer is four lines: the parameters, m, v, and "T loss". A program (graph, gradients, C) is built once per (MODE, F, A, H) and
// batch capacity (N rounded up to a power of two, at least 64; the rows above N have weight 0), then reused by every request.
#include <cmath>
#include <cstdio>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "nfcuop_np.hpp"
#include "nfcuop_onnxgrad.hpp"

using namespace nfcuop;
using namespace nfcuop::np;

namespace {

// The policy network, its loss and the loss' gradients for a batch capacity.
struct Prog {
  Session np;
  Tensor x, y, c, io, w1, b1, w2, b2, pa, loss;
  std::vector<Tensor> outs;
  int64_t cap;

  Prog(const std::string& mode, int64_t F, int64_t A, int64_t H, int64_t n) : cap(n) {
    np.default_float = DType::Float64;
    np.backend = ut::Session::Backend::C;
    x = np.placeholder("x", {n, F}); y = np.placeholder("y", {n, A}); c = np.placeholder("c", {n}); io = np.placeholder("io", {n});
    w1 = np.placeholder("w1", {H, F}); b1 = np.placeholder("b1", {H}); w2 = np.placeholder("w2", {A, H}); b2 = np.placeholder("b2", {A});
    Tensor logits = matmul(tanh(matmul(x, w1.T()) + b1), w2.T()) + b2;
    pa = (softmax(logits, 1) * y).sum(1);                                     // the probability of the action taken, per row
    loss = mode == "bc" ? -(c * log(pa)).sum() : -(c * pa * io).sum();        // c: the weight of a row
    outs = {loss};
    for (const Tensor& g : grad(loss, {w1, b1, w2, b2})) outs.push_back(g);
  }
};

std::map<std::string, std::unique_ptr<Prog>> progs;

Prog& program(const std::string& mode, int64_t F, int64_t A, int64_t H, int64_t N) {
  int64_t cap = 64;
  while (cap < N) cap *= 2;
  const std::string key = mode + "/" + std::to_string(F) + "/" + std::to_string(A) + "/" + std::to_string(H) + "/" + std::to_string(cap);
  auto& p = progs[key];
  if (!p) p.reset(new Prog(mode, F, A, H, cap));
  return *p;
}

Array arr(const std::vector<double>& v, const Shape& s) { return Array::from_doubles(DType::Float64, s, v); }

// returns false at end of input
bool serve() {
  std::string mode;
  int64_t F, A, H, N, epochs;
  double lr, clip;
  if (!(std::cin >> mode)) return false;
  std::cin >> F >> A >> H >> N >> epochs >> lr >> clip;
  size_t P;
  std::cin >> P;
  if (!std::cin || P != static_cast<size_t>(H * F + H + A * H + A) || (mode != "bc" && mode != "ppo")) throw Error("decide_train: bad header");
  std::vector<double> params(P), m(P), v(P);
  for (double& p : params) std::cin >> p;
  double t0;
  std::cin >> t0;
  for (double& p : m) std::cin >> p;
  for (double& p : v) std::cin >> p;
  Prog& prog = program(mode, F, A, H, N);
  const int64_t cap = prog.cap;
  std::vector<double> X(static_cast<size_t>(cap * F), 0.0), Y(static_cast<size_t>(cap * A), 0.0), adv(static_cast<size_t>(cap), 0.0), old(static_cast<size_t>(cap), 1.0);
  for (int64_t i = 0; i < cap; i++) Y[static_cast<size_t>(i * A)] = 1.0;   // the padding rows: action 0, weight 0 below
  for (int64_t i = 0; i < N; i++) {
    for (int64_t k = 0; k < F; k++) std::cin >> X[static_cast<size_t>(i * F + k)];
    int a;
    std::cin >> a >> adv[static_cast<size_t>(i)] >> old[static_cast<size_t>(i)];
    Y[static_cast<size_t>(i * A)] = 0.0;
    Y[static_cast<size_t>(i * A + a)] = 1.0;
  }
  if (!std::cin) throw Error("decide_train: short input");

  std::vector<double> c_row(static_cast<size_t>(cap), 0.0), io_row(static_cast<size_t>(cap));
  for (int64_t i = 0; i < cap; i++) io_row[static_cast<size_t>(i)] = 1.0 / old[static_cast<size_t>(i)];
  double last_loss = 0, t = t0;
  for (int64_t e = 0; e < epochs; e++) {
    std::map<std::string, Array> feeds;
    size_t o = 0;
    auto take = [&](size_t n) { std::vector<double> s(params.begin() + static_cast<long>(o), params.begin() + static_cast<long>(o + n)); o += n; return s; };
    feeds["w1"] = arr(take(static_cast<size_t>(H * F)), {H, F});
    feeds["b1"] = arr(take(static_cast<size_t>(H)), {H});
    feeds["w2"] = arr(take(static_cast<size_t>(A * H)), {A, H});
    feeds["b2"] = arr(take(static_cast<size_t>(A)), {A});
    feeds["x"] = arr(X, {cap, F});
    feeds["y"] = arr(Y, {cap, A});
    feeds["io"] = arr(io_row, {cap});
    if (mode == "bc") {
      for (int64_t i = 0; i < N; i++) c_row[static_cast<size_t>(i)] = 1.0 / static_cast<double>(N);
    } else {   // the clipped objective: a row outside the trust region has no gradient this epoch
      feeds["c"] = arr(std::vector<double>(static_cast<size_t>(cap), 0.0), {cap});
      Array probs = prog.np.eval(prog.pa, feeds);
      for (int64_t i = 0; i < N; i++) {
        const size_t k = static_cast<size_t>(i);
        const double ratio = probs.data[k].as_double() / old[k];
        const bool live = adv[k] > 0 ? ratio <= 1 + clip : ratio >= 1 - clip;
        c_row[k] = live ? adv[k] / static_cast<double>(N) : 0.0;
      }
    }
    feeds["c"] = arr(c_row, {cap});
    std::vector<Array> r = prog.np.eval_all(prog.outs, feeds);
    last_loss = r[0].data[0].as_double();
    std::vector<double> g;
    for (size_t k = 1; k < r.size(); k++)
      for (const Scalar& s : r[k].data) g.push_back(s.as_double());
    t += 1;
    for (size_t k = 0; k < P; k++) {   // Adam on the loss (a descent step)
      m[k] = 0.9 * m[k] + 0.1 * g[k];
      v[k] = 0.999 * v[k] + 0.001 * g[k] * g[k];
      params[k] -= lr * (m[k] / (1 - std::pow(0.9, t))) / (std::sqrt(v[k] / (1 - std::pow(0.999, t))) + 1e-8);
    }
  }
  for (const std::vector<double>* vec : {&params, &m, &v}) {
    for (size_t k = 0; k < P; k++) std::printf("%.17g%s", (*vec)[k], k + 1 < P ? " " : "\n");
  }
  std::printf("%.0f %.17g\n", t, last_loss);
  std::fflush(stdout);
  return true;
}

}  // namespace

int main() {
  try {
    while (serve()) {}
  } catch (const std::exception& e) {
    std::fprintf(stderr, "decide_train: %s\n", e.what());
    return 1;
  }
  return 0;
}
