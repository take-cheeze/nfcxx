// Convolutions and poolings found again in a UOp graph (internal; used by nfcuop_coreml.cpp).
//
// A UOp graph has no convolution: hir lowers a Conv to one product of the weights at a kernel position and the slice of the input that
// position reads, for each position, and adds them up; a pooling is the maximum or the sum of such slices. match_window takes the root of
// such a chain and gives the window it is, or nothing. It does not look for the operations of the lowering: it follows the index of an
// element of the chain through the movement operations down to the input and to the weights, as sums of (digit of an output axis) * stride
// + offset, and asks that these are the indices of a window. So any chain that means the same matches, and one that does not is refused.
#pragma once
#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <numeric>
#include <set>
#include <vector>

#include "nfcuop.hpp"

namespace nfcuop {
namespace window {

struct Window {
  enum Kind { Conv, Max, Sum } kind = Conv;
  const UOp* x = nullptr;       // the input
  Shape perm;                   // of x's axes: the batch, the channels, the two spatial ones; axes of 1 may be among the batch's
  int64_t batch = 1, channels = 1;   // of x after perm: [batch, channels, in[0], in[1]]
  bool one = false;             // one spatial axis: in[1] is 1 and no axis of x
  // The element at `at` of the output reads in[k] at from[k] + at * stride[k] + j * dilation[k], for j < kernel[k]; outside x there are zeros.
  int64_t in[2] = {1, 1}, out[2] = {1, 1}, kernel[2] = {1, 1}, stride[2] = {1, 1}, dilation[2] = {1, 1}, from[2] = {0, 0};
  bool infinite = false;       // Max: outside x there is -inf
  int64_t groups = 1;
  std::vector<float> weights;   // Conv: [outputs, channels / groups, kernel[0], kernel[1]]
  int64_t outputs = 1;          // channels of the result
  // The result, [batch, outputs, out[0], out[1]], reshaped to `digits` and permuted by `back`, has the elements of the chain in their order.
  Shape digits, back;
};

namespace detail {

struct Digit { int atom; int64_t by; };   // (the atom's value) * by
struct Index {
  std::vector<Digit> d;
  int64_t off = 0;
  bool out = false;   // may be outside of the axis, where the element is 0
};
struct Split { int atom; int64_t low; };   // an atom that must be two: value = high * low + ...

// The axes of the chain, and the axes that terms are summed over, as mixed-radix numbers of atoms, the high digit first.
struct Atoms {
  std::vector<std::vector<int64_t>> radix;   // of root r: atom r * 64 + position
  int64_t size(int a) const { return radix[static_cast<size_t>(a / 64)][static_cast<size_t>(a % 64)]; }
  Index index(size_t root) const {
    Index x;
    int64_t by = 1;
    for (size_t k = radix[root].size(); k-- > 0;) {
      if (radix[root][k] > 1) x.d.insert(x.d.begin(), Digit{static_cast<int>(root * 64 + k), by});
      by *= radix[root][k];
    }
    return x;
  }
  bool split(const Split& s) {
    auto& r = radix[static_cast<size_t>(s.atom / 64)];
    const size_t k = static_cast<size_t>(s.atom % 64);
    if (r.size() >= 60) return false;
    r[k] /= s.low;
    r.insert(r.begin() + static_cast<std::ptrdiff_t>(k) + 1, s.low);
    return true;
  }
  int64_t most(const Index& x) const {
    int64_t m = x.off;
    for (const Digit& d : x.d) m += d.by * (size(d.atom) - 1);
    return m;
  }
};

using Indices = std::vector<Index>;
struct Stop {};   // not a window

// The index of an element of a reshape's source: `at` indexes `to`.
inline Indices reshaped(const Atoms& atoms, const Indices& at, const Shape& to, const Shape& from) {
  Indices r(from.size());
  for (size_t k = 0; k < to.size(); k++) if (to[k] == 1 && at[k].out) throw Stop{};
  size_t i = 0, j = 0;
  for (;;) {
    while (i < to.size() && to[i] == 1) i++;
    while (j < from.size() && from[j] == 1) j++;
    if (i == to.size() || j == from.size()) break;
    size_t ie = i + 1, je = j + 1;
    int64_t p = to[i], q = from[j];
    while (p != q) {
      if (p < q) p *= to[ie++];
      else q *= from[je++];
    }
    if (ie == i + 1 && je == j + 1) {
      r[j] = at[i];
    } else {
      Index all;   // the place in the elements of these axes
      int64_t by = 1;
      for (size_t k = ie; k-- > i;) {
        if (at[k].out) throw Stop{};
        for (const Digit& d : at[k].d) all.d.push_back({d.atom, d.by * by});
        all.off += at[k].off * by;
        by *= to[k];
      }
      std::sort(all.d.begin(), all.d.end(), [](const Digit& x, const Digit& y) { return x.by > y.by; });
      by = q;
      for (size_t k = j; k < je; k++) {
        by /= from[k];
        Index rest;
        for (const Digit& d : all.d) (d.by % by ? rest : r[k]).d.push_back(d.by % by ? d : Digit{d.atom, d.by / by});
        rest.off = all.off % by;
        r[k].off = all.off / by;
        if (atoms.most(rest) >= by) {   // a digit that goes on into the next axis is two digits
          for (const Digit& d : rest.d) {
            const int64_t low = by / d.by;
            if (by % d.by == 0 && atoms.size(d.atom) > low && atoms.size(d.atom) % low == 0) throw Split{d.atom, low};
          }
          throw Stop{};
        }
        all = rest;
      }
    }
    i = ie;
    j = je;
  }
  return r;
}

struct Place { const UOp* node; Indices at; };

// The nodes from u down through the movement operations, each with the index of the element of it that is u's at `at`.
inline std::vector<Place> follow(const Atoms& atoms, const UOp* u, Indices at) {
  std::vector<Place> path{{u, at}};
  while (is_movement(u->op)) {
    const UOp* s = u->src[0];
    const size_t r = s->shape.size();
    Indices to(r);
    if (u->op == Op::Reshape) {
      try {
        to = reshaped(atoms, at, u->shape, s->shape);
      } catch (const Stop&) {
        return path;
      }
    } else {
      for (size_t k = 0; k < r; k++) {
        const Index& x = at[k];
        switch (u->op) {
          case Op::Permute: to[static_cast<size_t>(u->arg[k])] = x; break;
          case Op::Expand:
            if (s->shape[k] == u->shape[k]) to[k] = x;
            else if (x.out) return path;
            break;
          case Op::Shrink:
            if (x.out && s->shape[k] != u->shape[k]) return path;   // (what was cut off is not what is outside)
            to[k] = x;
            to[k].off += u->arg[k];
            break;
          case Op::Pad:
            to[k] = x;
            to[k].off -= u->arg[k];
            to[k].out = x.out || to[k].off < 0 || atoms.most(to[k]) >= s->shape[k];
            break;
          default: return path;   // Flip
        }
      }
    }
    u = s;
    at = std::move(to);
    path.push_back({u, at});
  }
  return path;
}

inline bool same_digits(const Indices& a, const Indices& b) {
  for (size_t k = 0; k < a.size(); k++) {
    if (a[k].d.size() != b[k].d.size()) return false;
    for (size_t j = 0; j < a[k].d.size(); j++)
      if (a[k].d[j].atom != b[k].d[j].atom || a[k].d[j].by != b[k].d[j].by) return false;
  }
  return true;
}

struct Term { std::vector<Place> x; Indices w; const UOp* weights = nullptr; };

using WeightsOf = std::function<const Array*(const UOp*)>;

inline Term term_of(Atoms& atoms, const UOp* leaf, size_t axes, const Indices& at, const WeightsOf& weights_of, bool product) {
  Term t;
  std::vector<Place> path = follow(atoms, leaf, at);
  if (!product) {
    t.x = path;
    return t;
  }
  const UOp* u = path.back().node;
  Indices in = path.back().at;
  for (const Index& i : in) if (i.out) throw Stop{};
  if (u->op == Op::ReduceSum) {
    size_t root = axes;
    for (int64_t a : u->arg) {
      const int64_t n = u->src[0]->shape[static_cast<size_t>(a)];
      if (atoms.radix.size() <= root) atoms.radix.push_back({n});
      int64_t size = 1;
      for (int64_t r : atoms.radix[root]) size *= r;
      if (size != n) throw Stop{};   // (another term's sum was over another number)
      in[static_cast<size_t>(a)] = atoms.index(root++);
    }
    u = u->src[0];
  }
  if (u->op != Op::Mul || u->dtype != DType::Float32) throw Stop{};
  for (size_t k = 0; k < 2; k++) {
    const std::vector<Place> w = follow(atoms, u->src[k], in);
    if (w.back().node->op != Op::Var || !weights_of(w.back().node)) continue;
    for (const Index& i : w.back().at) if (i.out) throw Stop{};
    t.w = w.back().at;
    t.weights = w.back().node;
    t.x = follow(atoms, u->src[1 - k], in);
    return t;
  }
  throw Stop{};
}

inline bool full(const Atoms& atoms, const Index& x, int64_t size) {   // every index of the axis once, the high digit first
  if (x.off || x.out) return false;
  int64_t by = 1;
  for (size_t k = x.d.size(); k-- > 0;) {
    if (x.d[k].by != by) return false;
    by *= atoms.size(x.d[k].atom);
  }
  return by == size;
}

// The window that the terms are of the node `x`, which is in each term's path.
inline bool window_of(const Atoms& atoms, size_t axes, const std::vector<Term>& terms, const std::vector<const Indices*>& at, const UOp* x, const WeightsOf& weights_of, Window* w) {
  const Indices& first = *at[0];
  const size_t r = first.size(), n = terms.size();
  for (size_t t = 1; t < n; t++)
    if (!same_digits(first, *at[t]) || (terms[0].weights && !same_digits(terms[0].w, terms[t].w))) return false;
  std::set<int> in_w, in_x;
  for (const Index& i : terms[0].w) for (const Digit& d : i.d) in_w.insert(d.atom);
  for (const Index& i : first) for (const Digit& d : i.d) if (!in_x.insert(d.atom).second) return false;
  auto summed = [&](int atom) { return static_cast<size_t>(atom / 64) >= axes; };
  auto lone = [&](size_t k) { return first[k].d.size() == 1 && !in_w.count(first[k].d[0].atom) && !summed(first[k].d[0].atom); };
  std::vector<size_t> spatial;
  for (size_t k = 0; k < r; k++) {
    bool plain = true;
    for (size_t t = 0; t < n; t++) plain = plain && full(atoms, (*at[t])[k], x->shape[k]);
    if (plain) continue;
    if (!first[k].d.empty() && !lone(k)) return false;
    spatial.push_back(k);
  }
  if (spatial.empty() || spatial.size() > 2) return false;
  if (spatial.size() == 1) {   // the axis beside it that the kernel is 1 along
    const size_t s = spatial[0];
    if (s + 1 < r && lone(s + 1)) spatial.push_back(s + 1);
    else if (s > 1 && lone(s - 1)) spatial.insert(spatial.begin(), s - 1);
  }
  w->x = x;
  w->one = spatial.size() == 1;
  // the kernel: a grid of offsets
  std::vector<int64_t> place(n, 0);
  std::vector<int> atom_of(2, -1);
  for (size_t i = 0; i < spatial.size(); i++) {
    const size_t axis = spatial[i], k = i;
    int64_t low = first[axis].off, high = low, step = 0;
    for (size_t t = 0; t < n; t++) {
      const int64_t o = (*at[t])[axis].off;
      low = std::min(low, o);
      high = std::max(high, o);
      step = std::gcd(step, std::abs(o - first[axis].off));
    }
    w->from[k] = low;
    w->dilation[k] = step ? step : 1;
    w->kernel[k] = (high - low) / w->dilation[k] + 1;
    w->in[k] = x->shape[axis];
    if (!first[axis].d.empty()) {
      atom_of[k] = first[axis].d[0].atom;
      w->stride[k] = first[axis].d[0].by;
      w->out[k] = atoms.size(atom_of[k]);
    }
    for (size_t t = 0; t < n; t++) place[t] = place[t] * w->kernel[k] + ((*at[t])[axis].off - low) / w->dilation[k];
  }
  const int64_t positions = w->kernel[0] * w->kernel[1];
  if (positions > 4 * static_cast<int64_t>(n) || std::set<int64_t>(place.begin(), place.end()).size() != n) return false;
  if (w->kind != Window::Conv && positions != static_cast<int64_t>(n)) return false;   // (a hole in a kernel is a weight of 0)
  // the other axes of x: the batch's, and the channels': the groups, then what is summed
  std::vector<int> batch, group, sum, outputs;
  Shape channels;
  size_t last = r;
  if (w->kind != Window::Conv)
    for (size_t k = 0; k < r; k++) if (std::find(spatial.begin(), spatial.end(), k) == spatial.end() && x->shape[k] > 1) last = k;
  for (size_t k = 0; k < r; k++) {
    if (std::find(spatial.begin(), spatial.end(), k) != spatial.end()) continue;
    bool of_batch = true, of_channels = true;
    for (const Digit& d : first[k].d) (in_w.count(d.atom) || summed(d.atom) ? of_batch : of_channels) = false;
    if (w->kind != Window::Conv) of_batch = k != last;
    if (!of_batch && !of_channels && w->kind == Window::Conv) return false;
    if (of_batch) {
      w->perm.push_back(static_cast<int64_t>(k));
      w->batch *= x->shape[k];
      for (const Digit& d : first[k].d) batch.push_back(d.atom);
      continue;
    }
    channels.push_back(static_cast<int64_t>(k));
    w->channels *= x->shape[k];
    for (const Digit& d : first[k].d) {
      if (!summed(d.atom) && !sum.empty()) return false;
      (summed(d.atom) ? sum : group).push_back(d.atom);
    }
  }
  w->perm.insert(w->perm.end(), channels.begin(), channels.end());
  for (size_t k : spatial) w->perm.push_back(static_cast<int64_t>(k));
  auto count = [&](const std::vector<int>& v) { int64_t m = 1; for (int a : v) m *= atoms.size(a); return m; };
  for (int a : in_w) {
    if (summed(a) && !in_x.count(a)) return false;
    if (!summed(a) && !in_x.count(a)) outputs.push_back(a);   // (in the order of the chain's axes)
  }
  w->groups = w->kind == Window::Conv ? count(group) : 1;
  w->outputs = w->kind == Window::Conv ? w->groups * count(outputs) : w->channels;
  // the result's digits, and where each is in the chain
  std::vector<int> made = batch;
  made.insert(made.end(), group.begin(), group.end());
  made.insert(made.end(), outputs.begin(), outputs.end());
  for (int a : atom_of) if (a >= 0) made.push_back(a);
  std::vector<int> want;
  for (size_t root = 0; root < axes; root++)
    for (size_t k = 0; k < atoms.radix[root].size(); k++) if (atoms.radix[root][k] > 1) want.push_back(static_cast<int>(root * 64 + k));
  if (made.size() != want.size()) return false;
  std::vector<size_t> where;
  for (int a : want) {
    const auto it = std::find(made.begin(), made.end(), a);
    if (it == made.end()) return false;
    where.push_back(static_cast<size_t>(it - made.begin()));
  }
  // digits that stay beside each other are one
  std::vector<bool> joined(made.size(), false);
  for (size_t k = 1; k < where.size(); k++) if (where[k] == where[k - 1] + 1) joined[where[k]] = true;
  std::vector<int64_t> piece(made.size());
  for (size_t k = 0; k < made.size(); k++) {
    if (joined[k]) w->digits.back() *= atoms.size(made[k]);
    else w->digits.push_back(atoms.size(made[k]));
    piece[k] = static_cast<int64_t>(w->digits.size()) - 1;
  }
  for (size_t k : where) if (!joined[k]) w->back.push_back(piece[k]);
  if (w->kind != Window::Conv) return true;
  // the weights
  const Array* data = weights_of(terms[0].weights);
  const Shape& ws = terms[0].weights->shape;
  Shape by(ws.size(), 1);
  for (size_t k = ws.size(); k-- > 1;) by[k - 1] = by[k] * ws[k];
  std::map<int, int64_t> step;   // an atom -> its stride in the weights
  for (size_t k = 0; k < ws.size(); k++) for (const Digit& d : terms[0].w[k].d) step[d.atom] += d.by * by[k];
  auto places = [&](std::vector<int> v) {
    std::vector<int64_t> p{0};
    for (int a : v) {
      std::vector<int64_t> more;
      for (int64_t b : p) for (int64_t j = 0; j < atoms.size(a); j++) more.push_back(b + j * step[a]);
      p = std::move(more);
    }
    return p;
  };
  std::vector<int> rows = group;
  rows.insert(rows.end(), outputs.begin(), outputs.end());
  const std::vector<int64_t> pr = places(rows), pc = places(sum);
  w->weights.assign(pr.size() * pc.size() * static_cast<size_t>(positions), 0.0f);
  for (size_t t = 0; t < n; t++) {
    int64_t at0 = 0;
    for (size_t k = 0; k < ws.size(); k++) at0 += terms[t].w[k].off * by[k];
    for (size_t i = 0; i < pr.size(); i++)
      for (size_t j = 0; j < pc.size(); j++)
        w->weights[(i * pc.size() + j) * static_cast<size_t>(positions) + static_cast<size_t>(place[t])] =
            static_cast<float>(data->data[static_cast<size_t>(at0 + pr[i] + pc[j])].f);
  }
  return true;
}

}  // namespace detail

// The window that the chain of Adds or Maxes with root u is. weights_of: the values of a Var whose values are known, else null.
inline bool match_window(const UOp* u, const detail::WeightsOf& weights_of, Window* out) {
  using namespace detail;
  if ((u->op != Op::Add && u->op != Op::Max) || u->dtype != DType::Float32) return false;
  std::vector<const UOp*> leaves, stack{u};
  while (!stack.empty()) {
    const UOp* x = stack.back();
    stack.pop_back();
    if (x->op == u->op) stack.insert(stack.end(), {x->src[1], x->src[0]});
    else leaves.push_back(x);
    if (leaves.size() + stack.size() > 1024) return false;
  }
  const UOp* f = leaves[0];
  while (is_movement(f->op)) f = f->src[0];
  // the terms of a convolution are all sums of products, or products (of one channel per group)
  const bool product = u->op == Op::Add && (f->op == Op::Mul || (f->op == Op::ReduceSum && f->src[0]->op == Op::Mul));
  for (const UOp* l : leaves) {
    if (product && l->op == Op::Mul) continue;
    if (!is_movement(l->op) && !(product && l->op == Op::ReduceSum)) return false;
  }
  if (!product && leaves.size() < 4) return false;   // (x[1:] + x[:-1] is no pooling)
  Atoms start;
  for (int64_t d : u->shape) start.radix.push_back({d});
  const size_t axes = u->shape.size();
  for (int round = 0; round < 32; round++) {
    Atoms atoms = start;
    try {
      std::vector<Term> terms;
      for (const UOp* l : leaves) {
        Indices at;
        for (size_t k = 0; k < axes; k++) at.push_back(atoms.index(k));
        terms.push_back(term_of(atoms, l, axes, at, weights_of, product));
        if (terms.back().weights != terms[0].weights) return false;
      }
      // the lowest node that all of them read, with which they are a window: below a padding rather than above it
      for (size_t k = terms[0].x.size(); k-- > 0;) {
        const UOp* x = terms[0].x[k].node;
        std::vector<const Indices*> at;
        for (const Term& t : terms)
          for (const Place& p : t.x) if (p.node == x) { at.push_back(&p.at); break; }
        if (at.size() != terms.size()) continue;
        Window w;
        w.kind = product ? Window::Conv : u->op == Op::Max ? Window::Max : Window::Sum;
        if (window_of(atoms, axes, terms, at, x, weights_of, &w)) { *out = std::move(w); return true; }
      }
      return false;
    } catch (const Split& s) {
      if (!atoms.split(s)) return false;
      start = atoms;
    } catch (const Stop&) {
      return false;
    }
  }
  return false;
}

// A view of x: along each axis of x the elements begin + at * stride, at < count; then its axes in the order `perm` have u's elements in
// their order.
struct Slice {
  const UOp* x = nullptr;
  Shape begin, stride, count, perm;
};

// The slice with strides that the chain of movement operations at u is (x[::2] is a Pad, two Reshapes and Shrinks), of its lowest node.
inline bool match_slice(const UOp* u, Slice* out) {
  using namespace detail;
  Atoms atoms;
  Indices at;
  for (int64_t d : u->shape) atoms.radix.push_back({d});
  for (size_t k = 0; k < u->shape.size(); k++) at.push_back(atoms.index(k));
  std::vector<Place> path;
  try {
    path = follow(atoms, u, at);
  } catch (const Split&) {
    return false;
  }
  for (size_t p = path.size(); p-- > 1;) {
    Slice s;
    s.x = path[p].node;
    std::vector<std::pair<int, int64_t>> order;   // the axis of u, and x's
    bool ok = true, strided = false;
    for (size_t k = 0; ok && k < path[p].at.size(); k++) {
      const Index& x = path[p].at[k];
      ok = !x.out && x.d.size() <= 1;
      if (!ok) break;
      s.begin.push_back(x.off);
      s.stride.push_back(x.d.empty() ? 1 : x.d[0].by);
      s.count.push_back(x.d.empty() ? 1 : atoms.size(x.d[0].atom));
      strided |= s.stride.back() > 1;
      order.push_back({x.d.empty() ? 1 << 30 : x.d[0].atom, static_cast<int64_t>(k)});
    }
    if (!ok || !strided || numel(s.count) != numel(u->shape)) continue;
    std::stable_sort(order.begin(), order.end());
    for (const auto& o : order) s.perm.push_back(o.second);
    *out = std::move(s);
    return true;
  }
  return false;
}

}  // namespace window
}  // namespace nfcuop
