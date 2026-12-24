// Playout search shared by the game models in this directory (README.md).
//
// A model G is a cheap-to-copy simulator seen from one deciding side; everything else (enemies, dice) is the environment:
//   G::State                          plain data, holds its own `Rng rng`
//   int    legal(const State&, uint32_t* out)      at most kMaxActions codes; an action code means the same in every state
//   void   apply(State&, uint32_t)                 runs to the next decision of the deciding side, or to the end
//   bool   terminal(const State&)
//   double value(const State&)                     in [0, 1], of a terminal state
//   uint32_t rollout(const State&, Rng&)           the playout policy
//   void   priors(const State&, const uint32_t* a, int n, double* p)     how likely each action is the right one; the sum is 1
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace battlesim {

constexpr int kMaxActions = 128;

struct Rng {  // splitmix64: one word of state, so a State stays small and any playout can be replayed from its seed
  uint64_t s = 0;
#ifdef BATTLESIM_XORSHIFT32  // the generator of rpg2k.rb, for a comparison only
  void seed(uint64_t x) { s = uint32_t(x * 2654435761u) | 1; }
  uint64_t next() {
    uint32_t x = uint32_t(s);
    x ^= x << 13, x ^= x >> 17, x ^= x << 5;
    return uint64_t(s = x) << 32;
  }
#else
  void seed(uint64_t x) { s = x; }
  uint64_t next() {
    uint64_t z = (s += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
  }
#endif
  int range(int lo, int hi) {  // both ends included
    return lo + int((uint64_t(uint32_t(next() >> 32)) * uint64_t(hi - lo + 1)) >> 32);
  }
  bool percent(int p) { return range(0, 99) < p; }
  double unit() { return double(next() >> 11) * 0x1p-53; }
  bool chance(double p) { return unit() < p; }
};

inline uint64_t mix(uint64_t a, uint64_t b) {
  Rng r{a ^ (b * 0xd6e8feb86659fd93ull)};
  return r.next();
}

template <class G>
double playout(const G& g, typename G::State s, Rng& policy) {
  while (!g.terminal(s)) g.apply(s, g.rollout(s, policy));
  return g.value(s);
}

// Flat Monte Carlo with successive halving: every action gets the same playouts, the worse half is dropped, and so on. All
// actions of a round see the same seeds (common random numbers), which takes luck out of the comparison.
template <class G>
uint32_t flat_monte_carlo(const G& g, const typename G::State& root, int playouts, uint64_t seed) {
  struct Arm { uint32_t action; double sum; };
  uint32_t a[kMaxActions];
  int n = g.legal(root, a);
  Arm arm[kMaxActions];
  for (int i = 0; i < n; ++i) arm[i] = {a[i], 0};
  int rounds = 0;
  for (int m = n; m > 1; m = (m + 1) / 2) ++rounds;
  int k = 0;
  for (; n > 1; n = (n + 1) / 2) {
    const int upto = k + std::max(1, playouts / rounds / n);
    for (; k < upto; ++k)
      for (int i = 0; i < n; ++i) {
        typename G::State s = root;
        s.rng.s = mix(seed, 2 * k);  // never the real dice: the search must not see the future
        Rng policy{mix(seed, 2 * k + 1)};
        g.apply(s, arm[i].action);
        arm[i].sum += playout(g, s, policy);
      }
    std::stable_sort(arm, arm + n, [](const Arm& x, const Arm& y) { return x.sum > y.sum; });
  }
  return arm[0].action;
}

// Open-loop MCTS with priors (PUCT): a node is a sequence of actions, not a state, so dice need no chance nodes. The legal
// actions can differ between visits of one node; a child competes only in the visits in which it is available (as in ISMCTS).
template <class G>
class Mcts {
 public:
  explicit Mcts(const G& g, double c = 1.5) : g_(g), c_(c) {}

  uint32_t run(const typename G::State& root, int playouts, uint64_t seed) {
    uint32_t a[kMaxActions];
    if (g_.legal(root, a) == 1) return a[0];
    nodes_.assign(1, Node{});
    for (int k = 0; k < playouts; ++k) {
      typename G::State s = root;
      s.rng.s = mix(seed, 2 * k);
      Rng policy{mix(seed, 2 * k + 1)};
      path_.clear();
      int at = 0;
      bool grown = false;
      while (!grown && !g_.terminal(s)) {
        at = descend(at, s, grown);
        path_.push_back(at);
        g_.apply(s, nodes_[at].action);
      }
      const double v = playout(g_, s, policy);
      nodes_[0].visits += 1, nodes_[0].sum += v;
      for (int i : path_) nodes_[i].visits += 1, nodes_[i].sum += v;
    }
    int best = -1;
    for (int i = nodes_[0].child; i >= 0; i = nodes_[i].sibling)
      if (best < 0 || nodes_[i].visits > nodes_[best].visits) best = i;
    return nodes_[best].action;
  }

 private:
  struct Node {
    uint32_t action = 0;
    int child = -1, sibling = -1;
    int visits = 0, available = 0;
    double sum = 0;
  };

  int descend(int at, const typename G::State& s, bool& grown) {
    uint32_t a[kMaxActions];
    double p[kMaxActions];
    const int n = g_.legal(s, a);
    g_.priors(s, a, n, p);
    // An action not tried yet is taken to be a little worse than what this node has given so far.
    const double unknown = nodes_[at].visits ? nodes_[at].sum / nodes_[at].visits - 0.05 : 0.5;
    int best = -1;
    double top = -1e9;
    uint32_t action = 0;
    for (int i = 0; i < n; ++i) {
      int c = nodes_[at].child;
      while (c >= 0 && nodes_[c].action != a[i]) c = nodes_[c].sibling;
      const int visits = c < 0 ? 0 : nodes_[c].visits, available = c < 0 ? nodes_[at].visits : ++nodes_[c].available;
      const double u = (visits ? nodes_[c].sum / visits : unknown) + c_ * p[i] * std::sqrt(available + 1.0) / (1 + visits);
      if (u > top) top = u, best = c, action = a[i];
    }
    if (best >= 0) return best;
    grown = true;
    Node d;
    d.action = action;
    d.available = nodes_[at].visits + 1;
    d.sibling = nodes_[at].child;
    nodes_.push_back(d);
    return nodes_[at].child = int(nodes_.size()) - 1;
  }

  const G& g_;
  double c_;
  std::vector<Node> nodes_;
  std::vector<int> path_;
};

}  // namespace battlesim
