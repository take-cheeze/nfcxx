// The algorithms for std::execution::par_unseq, included once for each way the policy can be passed (NFCXX_PAR_UNSEQ is the
// parameter's type). With one of them missing, the library's overload for any policy would take that call to the host's threads.
namespace std {

template <class It, class F>
void for_each(NFCXX_PAR_UNSEQ , It first, It last, F f) {
  if constexpr (nfcxx_stdpar::random_access<It>)
    nfcxx_stdpar::launch(nfcxx_stdpar::each_body<It, F>{first, f}, static_cast<size_t>(last - first));
  else
    std::for_each(first, last, f);
}

template <class It, class Size, class F>
It for_each_n(NFCXX_PAR_UNSEQ , It first, Size n, F f) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    if (n <= 0) return first;
    nfcxx_stdpar::launch(nfcxx_stdpar::each_body<It, F>{first, f}, static_cast<size_t>(n));
    return first + n;
  } else {
    return std::for_each_n(first, n, f);
  }
}

template <class It, class Out, class Op>
Out transform(NFCXX_PAR_UNSEQ , It first, It last, Out out, Op op) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>) {
    const size_t n = static_cast<size_t>(last - first);
#ifdef __NFCXX_STDPAR_CPU__
    if constexpr (is_same_v<It, Out>)
      if (first == out) {
        nfcxx_stdpar::launch(nfcxx_stdpar::map_self_body<Out, Op>{out, op}, n);
        return out + n;
      }
#endif
    nfcxx_stdpar::launch(nfcxx_stdpar::map_body<It, Out, Op>{first, out, op}, n);
    return out + n;
  } else {
    return std::transform(first, last, out, op);
  }
}

template <class It1, class It2, class Out, class Op>
Out transform(NFCXX_PAR_UNSEQ , It1 first, It1 last, It2 second, Out out, Op op) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2> && nfcxx_stdpar::random_access<Out>) {
    const size_t n = static_cast<size_t>(last - first);
#ifdef __NFCXX_STDPAR_CPU__
    if constexpr (is_same_v<It2, Out>)
      if (second == out && !nfcxx_stdpar::same_iterator(first, out)) {
        nfcxx_stdpar::launch(nfcxx_stdpar::zip_self_body<It1, Out, Op, false>{first, out, op}, n);
        return out + n;
      }
    if constexpr (is_same_v<It1, Out>)
      if (first == out && !nfcxx_stdpar::same_iterator(second, out)) {
        nfcxx_stdpar::launch(nfcxx_stdpar::zip_self_body<It2, Out, Op, true>{second, out, op}, n);
        return out + n;
      }
#endif
    nfcxx_stdpar::launch(nfcxx_stdpar::zip_body<It1, It2, Out, Op>{first, second, out, op}, n);
    return out + n;
  } else {
    return std::transform(first, last, second, out, op);
  }
}

template <class It, class T>
void fill(NFCXX_PAR_UNSEQ , It first, It last, const T &value) {
  if constexpr (nfcxx_stdpar::random_access<It>)
    nfcxx_stdpar::launch(nfcxx_stdpar::fill_body<It, T>{first, value}, static_cast<size_t>(last - first));
  else
    std::fill(first, last, value);
}

template <class It, class Size, class T>
It fill_n(NFCXX_PAR_UNSEQ , It first, Size n, const T &value) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    if (n <= 0) return first;
    nfcxx_stdpar::launch(nfcxx_stdpar::fill_body<It, T>{first, value}, static_cast<size_t>(n));
    return first + n;
  } else {
    return std::fill_n(first, n, value);
  }
}

template <class It, class Out>
Out copy(NFCXX_PAR_UNSEQ , It first, It last, Out out) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>) {
    const size_t n = static_cast<size_t>(last - first);
    nfcxx_stdpar::launch(nfcxx_stdpar::copy_body<It, Out>{first, out}, n);
    return out + n;
  } else {
    return std::copy(first, last, out);
  }
}

template <class It, class T, class R, class U>
T transform_reduce(NFCXX_PAR_UNSEQ , It first, It last, T init, R reduce_op, U unary) {
  if constexpr (nfcxx_stdpar::random_access<It>)
    return nfcxx_stdpar::reduce_indices(static_cast<size_t>(last - first), init, nfcxx_stdpar::get_one<It, U>{first, unary}, reduce_op);
  else
    return std::transform_reduce(first, last, init, reduce_op, unary);
}

template <class It1, class It2, class T, class R, class B>
T transform_reduce(NFCXX_PAR_UNSEQ , It1 first, It1 last, It2 second, T init, R reduce_op, B binary) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2>)
    return nfcxx_stdpar::reduce_indices(static_cast<size_t>(last - first), init,
                                        nfcxx_stdpar::get_two<It1, It2, B>{first, second, binary}, reduce_op);
  else
    return std::transform_reduce(first, last, second, init, reduce_op, binary);
}

template <class It1, class It2, class T>
T transform_reduce(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second, T init) {
  return std::transform_reduce(p, first, last, second, init, plus<>(), multiplies<>());
}

template <class It, class T, class Op>
T reduce(NFCXX_PAR_UNSEQ p, It first, It last, T init, Op op) {
  return std::transform_reduce(p, first, last, init, op, nfcxx_stdpar::same{});
}
template <class It, class T>
T reduce(NFCXX_PAR_UNSEQ p, It first, It last, T init) {
  return std::reduce(p, first, last, init, plus<>());
}
template <class It>
typename iterator_traits<It>::value_type reduce(NFCXX_PAR_UNSEQ p, It first, It last) {
  return std::reduce(p, first, last, typename iterator_traits<It>::value_type{}, plus<>());
}

}  // namespace std
