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

// ---- counts and searches: reductions ----
template <class It, class P>
typename iterator_traits<It>::difference_type count_if(NFCXX_PAR_UNSEQ , It first, It last, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It>)
    return static_cast<typename iterator_traits<It>::difference_type>(nfcxx_stdpar::reduce_indices(
        static_cast<size_t>(last - first), ptrdiff_t(0), nfcxx_stdpar::count_get<It, P>{first, pred}, plus<ptrdiff_t>()));
  else
    return std::count_if(first, last, pred);
}
template <class It, class T>
typename iterator_traits<It>::difference_type count(NFCXX_PAR_UNSEQ p, It first, It last, const T &value) {
  return std::count_if(p, first, last, nfcxx_stdpar::equals<T>{value});
}
template <class It, class P>
It find_if(NFCXX_PAR_UNSEQ , It first, It last, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    const size_t n = static_cast<size_t>(last - first);
    return first + nfcxx_stdpar::reduce_indices(n, n, nfcxx_stdpar::where_get<It, P>{first, pred, n}, nfcxx_stdpar::least{});
  } else {
    return std::find_if(first, last, pred);
  }
}
template <class It, class P>
It find_if_not(NFCXX_PAR_UNSEQ p, It first, It last, P pred) {
  return std::find_if(p, first, last, nfcxx_stdpar::negate<P>{pred});
}
template <class It, class T>
It find(NFCXX_PAR_UNSEQ p, It first, It last, const T &value) {
  return std::find_if(p, first, last, nfcxx_stdpar::equals<T>{value});
}
template <class It, class P>
bool any_of(NFCXX_PAR_UNSEQ p, It first, It last, P pred) {
  return std::find_if(p, first, last, pred) != last;
}
template <class It, class P>
bool none_of(NFCXX_PAR_UNSEQ p, It first, It last, P pred) {
  return std::find_if(p, first, last, pred) == last;
}
template <class It, class P>
bool all_of(NFCXX_PAR_UNSEQ p, It first, It last, P pred) {
  return std::find_if(p, first, last, nfcxx_stdpar::negate<P>{pred}) == last;
}
template <class It1, class It2, class P>
pair<It1, It2> mismatch(NFCXX_PAR_UNSEQ , It1 first, It1 last, It2 second, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2>) {
    const size_t n = static_cast<size_t>(last - first);
    const size_t at = nfcxx_stdpar::reduce_indices(n, n, nfcxx_stdpar::differ_get<It1, It2, P>{first, second, pred, n}, nfcxx_stdpar::least{});
    return {first + at, second + at};
  } else {
    return std::mismatch(first, last, second, pred);
  }
}
template <class It1, class It2>
pair<It1, It2> mismatch(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second) {
  return std::mismatch(p, first, last, second, equal_to<>());
}
template <class It1, class It2, class P>
bool equal(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second, P pred) {
  return std::mismatch(p, first, last, second, pred).first == last;
}
template <class It1, class It2>
bool equal(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second) {
  return std::mismatch(p, first, last, second, equal_to<>()).first == last;
}
template <class It, class C>
It is_sorted_until(NFCXX_PAR_UNSEQ , It first, It last, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    const size_t n = static_cast<size_t>(last - first);
    if (n < 2) return last;
    return first + nfcxx_stdpar::reduce_indices(n - 1, n, nfcxx_stdpar::unsorted_get<It, C>{first, comp, n}, nfcxx_stdpar::least{});
  } else {
    return std::is_sorted_until(first, last, comp);
  }
}
template <class It>
It is_sorted_until(NFCXX_PAR_UNSEQ p, It first, It last) {
  return std::is_sorted_until(p, first, last, less<>());
}
template <class It, class C>
bool is_sorted(NFCXX_PAR_UNSEQ p, It first, It last, C comp) {
  return std::is_sorted_until(p, first, last, comp) == last;
}
template <class It>
bool is_sorted(NFCXX_PAR_UNSEQ p, It first, It last) {
  return std::is_sorted_until(p, first, last, less<>()) == last;
}
template <class It, class C>
It min_element(NFCXX_PAR_UNSEQ , It first, It last, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    const size_t n = static_cast<size_t>(last - first);
    if (n == 0) return last;
    return first + nfcxx_stdpar::reduce_indices(n, size_t(0), nfcxx_stdpar::index_get{}, nfcxx_stdpar::extreme_op<It, C, false>{first, comp});
  } else {
    return std::min_element(first, last, comp);
  }
}
template <class It>
It min_element(NFCXX_PAR_UNSEQ p, It first, It last) {
  return std::min_element(p, first, last, less<>());
}
template <class It, class C>
It max_element(NFCXX_PAR_UNSEQ , It first, It last, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    const size_t n = static_cast<size_t>(last - first);
    if (n == 0) return last;
    return first + nfcxx_stdpar::reduce_indices(n, size_t(0), nfcxx_stdpar::index_get{}, nfcxx_stdpar::extreme_op<It, C, true>{first, comp});
  } else {
    return std::max_element(first, last, comp);
  }
}
template <class It>
It max_element(NFCXX_PAR_UNSEQ p, It first, It last) {
  return std::max_element(p, first, last, less<>());
}

// ---- loops ----
template <class It, class P, class T>
void replace_if(NFCXX_PAR_UNSEQ , It first, It last, P pred, const T &value) {
  if constexpr (nfcxx_stdpar::random_access<It>)
    nfcxx_stdpar::launch(nfcxx_stdpar::replace_body<It, P, T>{first, pred, value}, static_cast<size_t>(last - first));
  else
    std::replace_if(first, last, pred, value);
}
template <class It, class T>
void replace(NFCXX_PAR_UNSEQ p, It first, It last, const T &old, const T &value) {
  std::replace_if(p, first, last, nfcxx_stdpar::equals<T>{old}, value);
}
template <class It, class Out, class P, class T>
Out replace_copy_if(NFCXX_PAR_UNSEQ , It first, It last, Out out, P pred, const T &value) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>) {
    const size_t n = static_cast<size_t>(last - first);
    nfcxx_stdpar::launch(nfcxx_stdpar::replace_copy_body<It, Out, P, T>{first, out, pred, value}, n);
    return out + n;
  } else {
    return std::replace_copy_if(first, last, out, pred, value);
  }
}
template <class It, class Out, class T>
Out replace_copy(NFCXX_PAR_UNSEQ p, It first, It last, Out out, const T &old, const T &value) {
  return std::replace_copy_if(p, first, last, out, nfcxx_stdpar::equals<T>{old}, value);
}
template <class It, class Size, class Out>
Out copy_n(NFCXX_PAR_UNSEQ , It first, Size n, Out out) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>) {
    if (n <= 0) return out;
    nfcxx_stdpar::launch(nfcxx_stdpar::copy_body<It, Out>{first, out}, static_cast<size_t>(n));
    return out + n;
  } else {
    return std::copy_n(first, n, out);
  }
}
template <class It1, class It2>
It2 swap_ranges(NFCXX_PAR_UNSEQ , It1 first, It1 last, It2 second) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2>) {
    const size_t n = static_cast<size_t>(last - first);
    nfcxx_stdpar::launch(nfcxx_stdpar::swap_body<It1, It2>{first, second}, n);
    return second + n;
  } else {
    return std::swap_ranges(first, last, second);
  }
}
template <class It>
void reverse(NFCXX_PAR_UNSEQ , It first, It last) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    const size_t n = static_cast<size_t>(last - first);
    nfcxx_stdpar::launch(nfcxx_stdpar::reverse_body<It>{first, n}, n / 2);
  } else {
    std::reverse(first, last);
  }
}
template <class It, class Out>
Out reverse_copy(NFCXX_PAR_UNSEQ , It first, It last, Out out) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>) {
    const size_t n = static_cast<size_t>(last - first);
    nfcxx_stdpar::launch(nfcxx_stdpar::reverse_copy_body<It, Out>{first, out, n}, n);
    return out + n;
  } else {
    return std::reverse_copy(first, last, out);
  }
}
template <class It, class Out, class Op>
Out adjacent_difference(NFCXX_PAR_UNSEQ , It first, It last, Out out, Op op) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>) {
    const size_t n = static_cast<size_t>(last - first);
    nfcxx_stdpar::launch(nfcxx_stdpar::difference_body<It, Out, Op>{first, out, op}, n);
    return out + n;
  } else {
    return std::adjacent_difference(first, last, out, op);
  }
}
template <class It, class Out>
Out adjacent_difference(NFCXX_PAR_UNSEQ p, It first, It last, Out out) {
  return std::adjacent_difference(p, first, last, out, minus<>());
}

// ---- scans: two launches over pieces of the range ----
template <class It, class Out, class Op, class U, class T>
Out transform_inclusive_scan(NFCXX_PAR_UNSEQ , It first, It last, Out out, Op op, U unary, T init) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out> && is_trivially_copyable_v<T>)
    return nfcxx_stdpar::scan_indices(first, out, static_cast<size_t>(last - first), init, op, unary, true, true);
  else
    return std::transform_inclusive_scan(first, last, out, op, unary, init);
}
template <class It, class Out, class Op, class U>
Out transform_inclusive_scan(NFCXX_PAR_UNSEQ , It first, It last, Out out, Op op, U unary) {
  using T = decay_t<decltype(unary(*first))>;
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out> && is_trivially_copyable_v<T> && is_default_constructible_v<T>)
    return nfcxx_stdpar::scan_indices(first, out, static_cast<size_t>(last - first), T(), op, unary, true, false);
  else
    return std::transform_inclusive_scan(first, last, out, op, unary);
}
template <class It, class Out, class T, class Op, class U>
Out transform_exclusive_scan(NFCXX_PAR_UNSEQ , It first, It last, Out out, T init, Op op, U unary) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out> && is_trivially_copyable_v<T>)
    return nfcxx_stdpar::scan_indices(first, out, static_cast<size_t>(last - first), init, op, unary, false, true);
  else
    return std::transform_exclusive_scan(first, last, out, init, op, unary);
}
template <class It, class Out, class Op, class T>
Out inclusive_scan(NFCXX_PAR_UNSEQ p, It first, It last, Out out, Op op, T init) {
  return std::transform_inclusive_scan(p, first, last, out, op, nfcxx_stdpar::same{}, init);
}
template <class It, class Out, class Op>
Out inclusive_scan(NFCXX_PAR_UNSEQ p, It first, It last, Out out, Op op) {
  return std::transform_inclusive_scan(p, first, last, out, op, nfcxx_stdpar::same{});
}
template <class It, class Out>
Out inclusive_scan(NFCXX_PAR_UNSEQ p, It first, It last, Out out) {
  return std::transform_inclusive_scan(p, first, last, out, plus<>(), nfcxx_stdpar::same{});
}
template <class It, class Out, class T, class Op>
Out exclusive_scan(NFCXX_PAR_UNSEQ p, It first, It last, Out out, T init, Op op) {
  return std::transform_exclusive_scan(p, first, last, out, init, op, nfcxx_stdpar::same{});
}
template <class It, class Out, class T>
Out exclusive_scan(NFCXX_PAR_UNSEQ p, It first, It last, Out out, T init) {
  return std::transform_exclusive_scan(p, first, last, out, init, plus<>(), nfcxx_stdpar::same{});
}

// ---- sorts: both are the stable one ----
template <class It, class C>
void stable_sort(NFCXX_PAR_UNSEQ , It first, It last, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It> && is_trivially_copyable_v<typename iterator_traits<It>::value_type>) {
    const size_t n = static_cast<size_t>(last - first);
    if (n < 4096) std::stable_sort(first, last, comp);
    else nfcxx_stdpar::sort_indices(first, n, comp);
  } else {
    std::stable_sort(first, last, comp);
  }
}
template <class It>
void stable_sort(NFCXX_PAR_UNSEQ p, It first, It last) {
  std::stable_sort(p, first, last, less<>());
}
template <class It, class C>
void sort(NFCXX_PAR_UNSEQ p, It first, It last, C comp) {
  std::stable_sort(p, first, last, comp);
}
template <class It>
void sort(NFCXX_PAR_UNSEQ p, It first, It last) {
  std::stable_sort(p, first, last, less<>());
}

}  // namespace std
