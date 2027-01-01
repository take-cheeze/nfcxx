// A stdexec scheduler whose bulk algorithms run as device kernels (docs/notes/stdpar.md): the device is the one of the
// program's build, scripts/stdpar-build.rb's target (an NVIDIA GPU, this processor, a Hexagon DSP). The program includes this
// after its build has made lib/stdpar/nfcxx_stdpar.hpp the first header, and needs stdexec (github.com/NVIDIA/stdexec) and C++20.
//
//   nfcxx_stdexec::device_scheduler dev;
//   auto work = stdexec::schedule(dev) | stdexec::bulk(stdexec::par_unseq, n, [x, y, a](std::size_t i) { y[i] += a * x[i]; });
//   stdexec::sync_wait(std::move(work));
//
// schedule() completes at once on the thread that starts it, as stdexec's inline scheduler does. A bulk, bulk_chunked or
// bulk_unchunked that completes on this scheduler is the loop of a par_unseq algorithm: a kernel over the indices, launched and
// waited for when the work before it has completed, under the same rules (the function is copied as bytes; what the device
// cannot take, or reach in memory, runs on the host). It stays a loop of the host when its policy is seq, when its shape is no
// integer, and when the work before it sends values, which the function would take by reference.
#ifndef NFCXX_STDEXEC_HPP
#define NFCXX_STDEXEC_HPP
#include "nfcxx_stdpar.hpp"

#include <exec/sender_for.hpp>
#include <stdexec/execution.hpp>

#include <cstddef>
#include <type_traits>
#include <utility>

namespace nfcxx_stdexec {

// The loop body of a bulk function: index i, or the chunk [i, i + 1) of a chunked one.
template <class Fun, class Shape, bool Chunked> struct bulk_body {
  mutable Fun fun;
#if defined(__NFCXX_STDPAR_CPU__) && !defined(__NFCXX_STDPAR_DEVICE__)
  template <class W> void words(W &w, const void *base) const { nfcxx_stdpar::add_words(w, base, fun); }
#endif
  void operator()(std::size_t i) const {
    if constexpr (Chunked) fun(static_cast<Shape>(i), static_cast<Shape>(i + 1));
    else fun(static_cast<Shape>(i));
  }
};

// What runs when the work before a bulk has completed with the values vs: the loop, then the same values go on.
template <class Fun, class Shape, bool Chunked, bool Parallel> struct run_bulk {
  Shape shape;
  Fun fun;
  template <class... Vs> auto operator()(Vs &...vs) {
    if constexpr (sizeof...(Vs) == 0 && Parallel && std::is_integral_v<Shape>) {
      if (shape > 0) nfcxx_stdpar::launch(bulk_body<Fun, Shape, Chunked>{fun}, static_cast<std::size_t>(shape));
    } else if constexpr (Chunked) {
      fun(Shape(0), Shape(shape), vs...);
    } else {
      for (Shape i = 0; i != shape; ++i) fun(Shape(i), vs...);
    }
    return stdexec::just(std::move(vs)...);
  }
};

struct domain : stdexec::default_domain {
  template <class Sender, class Env>
    requires exec::sender_for<Sender, stdexec::bulk_chunked_t> || exec::sender_for<Sender, stdexec::bulk_unchunked_t>
  static auto transform_sender(stdexec::set_value_t, Sender &&sndr, const Env &) {
    auto &[tag, data, child] = sndr;
    auto &[pol, shape, fun] = data;
    using policy_t = std::decay_t<decltype(pol.__get())>;
    constexpr bool parallel = std::is_same_v<policy_t, stdexec::parallel_policy> || std::is_same_v<policy_t, stdexec::parallel_unsequenced_policy>;
    constexpr bool chunked = exec::sender_for<Sender, stdexec::bulk_chunked_t>;
    using run_t = run_bulk<std::decay_t<decltype(fun)>, std::decay_t<decltype(shape)>, chunked, parallel>;
    return stdexec::let_value(STDEXEC::__forward_like<Sender>(child), run_t{shape, STDEXEC::__forward_like<Sender>(fun)});
  }
};

struct device_scheduler {
  using scheduler_concept = stdexec::scheduler_tag;

  struct attrs {
    constexpr auto query(stdexec::get_completion_scheduler_t<stdexec::set_value_t>) const noexcept -> device_scheduler { return {}; }
    constexpr auto query(stdexec::get_completion_domain_t<stdexec::set_value_t>) const noexcept -> domain { return {}; }
  };
  template <class Receiver> struct opstate {
    using operation_state_concept = stdexec::operation_state_tag;
    void start() noexcept { stdexec::set_value(static_cast<Receiver &&>(rcvr)); }
    Receiver rcvr;
  };
  struct sender {
    using sender_concept = stdexec::sender_tag;
    using completion_signatures = stdexec::completion_signatures<stdexec::set_value_t()>;
    template <class Receiver> static auto connect(Receiver rcvr) noexcept -> opstate<Receiver> { return {static_cast<Receiver &&>(rcvr)}; }
    static constexpr auto get_env() noexcept -> attrs { return {}; }
  };

  static constexpr auto schedule() noexcept -> sender { return {}; }
  constexpr auto query(stdexec::get_completion_scheduler_t<stdexec::set_value_t>) const noexcept -> device_scheduler { return {}; }
  constexpr auto query(stdexec::get_completion_domain_t<stdexec::set_value_t>) const noexcept -> domain { return {}; }
  constexpr auto operator==(const device_scheduler &) const noexcept -> bool = default;
};

}  // namespace nfcxx_stdexec
#endif
